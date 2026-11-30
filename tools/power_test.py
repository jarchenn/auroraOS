#!/usr/bin/env python3
"""1.4 power-management acceptance suite (QEMU only; see STATUS.md for what
needs real hardware). Every wait is on a real signal: a QMP event (SUSPEND,
WAKEUP) or a guest marker; there are no retries.

  s3-100-cycles-devices  100 consecutive S3 cycles (guest `powertest cycles
                         100`, harness answers each QMP SUSPEND with
                         system_wakeup) with e1000e, NVMe, AHCI, xHCI (USB
                         keyboard + stick), HDA and a virtio data disk; then
                         DHCP after the last resume, an HTTP fetch, NVMe/AHCI/
                         USB-stick data written before the cycles read back,
                         HDA playback bit-exact in QEMU's wav capture, a
                         command typed on the USB keyboard in the Terminal
  s3-virtio-net          10 cycles on virtio-net + virtio-blk: DHCP, fetch,
                         /home on the data disk still writable
  s3-seabios             10 cycles with the BIOS (SeaBIOS) wake path
  s3-desktop-entry-points  Terminal `systemctl suspend`, Terminal `sleep`, the
                         Aurora menu's Sleep item and Settings > Display >
                         Sleep each suspend; the screen is the same after
                         resume; PS/2 keyboard and mouse still work
  battery-lid-button     test SSDT (tools/ssdt_power.py) + pc-testdev latch:
                         battery/AC/lid status and change events, menu-bar
                         indicator, lid close -> suspend (policy), power
                         button -> suspend (policy), backlight _BCM,
                         P-state change through _PCT seen by the host
  gpe-notify             PCI hot-plug GPE (device_add) -> \\_GPE._E01 ->
                         Notify -> /dev/power event
  idle-residency         idle residency and wakeups/s per CPU (HLT, and
                         MWAIT with -cpu max,+monitor and idle=mwait)

Set AURORA_TEST_SMP=N for N CPUs; --only NAME runs some; --cycles N
changes the 100. Results: build/test-results/power.json
"""
import argparse
import json
import os
import re
import shutil
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
import sounds  # noqa: E402
import ssdt_power  # noqa: E402
import network_test  # noqa: E402  (host HTTP server)
from qemu_harness import Guest, GuestError  # noqa: E402

SMP = int(os.environ.get("AURORA_TEST_SMP", "1"))
OUT = env.RESULTS
WORK = env.BUILD / f"power-work-smp{SMP}"
S3 = ["-global", "PIIX4_PM.disable_s3=0"]
results = []
CYCLES = 100


def scenario(fn):
    def wrapped():
        t0 = time.time()
        name = fn.__name__.replace("_", "-")
        try:
            detail = fn()
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"{'SKIP' if detail.startswith('SKIP') else 'PASS'}  {name}: {detail}", flush=True)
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


def no_lockdep(g):
    if "LOCKDEP:" in g.serial():
        raise GuestError("lock validator report in the serial log")


def autorun_guest(name, script, cmdline="", extra=(), firmware="uefi", **kw):
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=cmdline, autorun_script=script,
                        bios=(firmware == "bios"))
    return Guest(img, extra=S3 + list(extra), firmware=firmware, keep_dir=OUT / f"power-{name}", name=name, **kw)


def drive_cycles(g, n, per_cycle_timeout=300):
    """Answers each QMP SUSPEND with system_wakeup until the guest reports
    cycle n. Returns per-cycle wall times (suspend request -> resumed)."""
    times = []
    seen = len(g.events)
    for i in range(1, n + 1):
        t0 = time.time()
        idx, _ = g.wait_event("SUSPEND", timeout=per_cycle_timeout, after=seen)
        seen = idx + 1
        g.command("system_wakeup")
        idx, _ = g.wait_event("WAKEUP", timeout=60, after=seen)
        seen = idx + 1
        m = g.wait_for(rf"@@PT_(CYCLE n={i} \S+ ok=(\d)|FAIL .*)", timeout=per_cycle_timeout)
        check(m.group(0).startswith("@@PT_CYCLE") and m.group(2) == "1", f"cycle {i}: {m.group(0)}")
        times.append(time.time() - t0)
    return times


def resumed_markers(s):
    return re.findall(r"@@SUSPEND_RESUMED cycle=(\d+) aps=(\d+) parked=(\d+) pci=(\d+) errors=(\d+)", s)


def check_resumes(s, n):
    r = resumed_markers(s)
    check(len(r) >= n, f"{len(r)} resume markers for {n} cycles")
    bad = [x for x in r if x[4] != "0" or x[1] != x[2]]
    check(not bad, f"cycles with driver errors or APs not restarted: {bad[:5]}")
    check("SUSPEND_FAIL" not in s, "a suspend attempt failed")
    return r


def audio_args(wav):
    return ["-audiodev", f"wav,id=snd0,path={wav},out.frequency=48000,out.channels=2,out.format=s16",
            "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0"]


def locate(frames, ref):
    idx = {}
    probe = 16
    for j in range(0, len(ref) - probe, 997):
        idx[tuple(ref[j:j + probe])] = j
    for i in range(len(frames) - probe):
        j = idx.get(tuple(frames[i:i + probe]))
        if j is not None:
            return i - j
    return None


# ---- 100 cycles with every 0.8 driver ------------------------------------------

@scenario
def s3_100_cycles_devices():
    ports, servers = network_test.start_servers()
    wav = WORK / "capture.wav"
    if wav.exists():
        wav.unlink()
    nv, sa, stick, data = (blank(WORK / "nvme.img", 64), blank(WORK / "sata.img", 64), blank(WORK / "stick.img", 64),
                           blank(WORK / "data.img", 32))
    want = f"{zlib.crc32(network_test.BODY) & 0xFFFFFFFF:08x}"
    script = (f"blktest write nvme0 100 2000 7\nblktest write ahci0 50 1000 9\nblktest write usb0 10 800 5\n"
              f"echo pre-cycles\npowertest cycles {CYCLES}\ncat /dev/powerinfo\ncat /dev/hwinfo\n"
              f"blktest verify nvme0 100 2000 7\nblktest verify ahci0 50 1000 9\nblktest verify usb0 10 800 5\n"
              f"fetch http://10.0.2.2:{ports['http']}/data.bin\n"
              f"play /system/share/sounds/test.wav\ncat /dev/hwinfo\necho autorun-done\n")
    extra = (["-drive", f"file={nv},format=raw,if=none,id=nv0", "-device", "nvme,drive=nv0,serial=PWR0001",
              "-device", "ahci,id=ahci", "-drive", f"file={sa},format=raw,if=none,id=sa0",
              "-device", "ide-hd,drive=sa0,bus=ahci.0",
              # No i8042, so QMP send-key reaches the USB keyboard: input-send-event
              # naming a device aborts QEMU 11.1 without a display ("Property
              # 'qemu-fixed-text-console.device' not found"). PS/2 across S3 is
              # covered by s3-desktop-entry-points.
              "-machine", "i8042=off",
              "-device", "qemu-xhci,id=xhci", "-device", "usb-kbd,id=ukbd,bus=xhci.0",
              "-drive", f"file={stick},format=raw,if=none,id=stick", "-device", "usb-storage,bus=xhci.0,drive=stick"]
             + audio_args(wav))
    os.environ["AURORA_TEST_NIC"] = "e1000e"
    try:
        g = autorun_guest("cycles", script, extra=extra, network=True, data_disk=data)
        with g:
            g.wait_for(r"@@MIXER_READY", timeout=300, since=0)
            g.wait_for(r"pre-cycles", timeout=300, since=0)
            s0 = g.serial()
            check(len(re.findall(r"@@BLKTEST op=write dev=(nvme0|ahci0|usb0) sectors=\d+ bad=0", s0)) == 3,
                  "pre-cycle writes failed")
            t0 = time.time()
            times = drive_cycles(g, CYCLES)
            total = time.time() - t0
            g.wait_for(r"@@PT_CYCLES_DONE n=%d" % CYCLES, timeout=60)
            lease_after = len(g.serial())
            g.wait_for(r"autorun-done", timeout=600)
            time.sleep(0.5)
            s = g.serial()
            # DHCP: a full exchange after the last resume
            last_res = s.rfind("@@SUSPEND_RESUMED cycle=%d " % CYCLES)
            check(last_res >= 0, "no marker for the last resume")
            m = re.search(r"@@NET_UP ip=(\S+) gw=(\S+) dns=(\S+)", s[last_res:])
            check(m and m.group(1) == "10.0.2.15", "no DHCP lease after the last resume")
            # storage written before the cycles, read back after
            v = re.findall(r"@@BLKTEST op=verify dev=(\w+) sectors=\d+ bad=0 crc=(\w+)", s)
            w_ = re.findall(r"@@BLKTEST op=write dev=(\w+) sectors=\d+ bad=0 crc=(\w+)", s)
            check(len(v) == 3 and dict(v) == dict(w_), f"verify after the cycles: {v} vs {w_}")
            check(re.search(rf"fetch: 60000 body bytes in \d+ ms, crc32 {want}", s), "HTTP fetch after the cycles failed")
            plays = re.findall(r"@@PLAY frames=(\d+) crc=(\w+)", s)
            check(plays and plays[-1][0] == "48000", f"play after the cycles: {plays}")
            check_resumes(s, CYCLES)
            reenum = re.findall(r"@@USB_REENUM slot=\d+ port=\d+ hubport=\d+ vid=(\w+) pid=(\w+) driver=(\S+)", s)
            check(len(reenum) >= 2 * CYCLES, f"only {len(reenum)} USB re-enumerations in {CYCLES} cycles")
            mixer = len(re.findall(r"@@MIXER_SUSPEND", s)), len(re.findall(r"@@MIXER_RESUME", s))
            check(mixer[0] == CYCLES and mixer[1] == CYCLES, f"mixer notifications {mixer}")
            # USB keyboard: open the Terminal and run a command, typed over USB
            g.wait_for(r"AURORA_DESKTOP_READY", timeout=30, since=0)
            since = g.mark()
            g.key("ret")  # dismiss Welcome; the only keyboard is the USB one
            time.sleep(0.5)
            g.key("ctrl", "1")
            g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=since)
            time.sleep(0.5)
            since = g.mark()
            g.type_text("echo usb-after-s3-OK\n")
            g.wait_for(r"@@TERM usb-after-s3-OK", timeout=60, since=since)
            g.wait_for(r"@@USB_INPUT type=1 ", timeout=10, since=since)  # the keys came from the USB HID path
            no_lockdep(g)
            info = g.serial()
        devpm = re.findall(r"devpm name=(\S+) order=\d+ suspends=(\d+) resumes=(\d+) errors=(\d+)", info)
    finally:
        os.environ.pop("AURORA_TEST_NIC", None)
        for srv in servers:
            srv.shutdown()
    rate, ch, bits, frames = sounds.read_wav(wav)
    ref = sounds.test_samples()
    p = locate(frames, ref)
    check(p is not None and p >= 0, "the test sound played after the cycles is not in QEMU's capture")
    exact = sum(1 for a, b in zip(frames[p:p + len(ref)], ref) if a == b)
    hda = re.findall(r"hda codec=\S+ irq=\S+ irqs=(\d+) running=\d written=(\d+) played=(\d+) underruns=(\d+)", info)
    check(exact == len(ref), f"after the cycles only {exact} of {len(ref)} frames bit-exact "
                             f"(hda after play: irqs/written/played/underruns {hda[-1] if hda else '?'})")
    hooks = {d[0]: d for d in devpm}
    for drv in ("ahci", "nvme", "xhci", "e1000e", "hda", "virtio-blk", "display"):
        check(drv in hooks and hooks[drv][1] == str(CYCLES) and hooks[drv][2] == str(CYCLES) and hooks[drv][3] == "0",
              f"driver {drv}: {hooks.get(drv)}")
    times.sort()
    return (f"{CYCLES}/{CYCLES} cycles at -smp {SMP} (median {times[len(times) // 2]:.2f} s, max {times[-1]:.2f} s, "
            f"{total:.0f} s total); hooks ran {CYCLES}x each without error: {', '.join(sorted(hooks))}; USB devices "
            f"re-enumerated {len(reenum)}x; after the cycles: DHCP lease again, 60000-byte HTTP fetch crc {want}, "
            f"NVMe/AHCI/USB-stick data read back, 48000 frames bit-exact in the wav capture, a Terminal command "
            f"typed on the USB keyboard; mixer saw {CYCLES} suspend/resume notifications")


@scenario
def s3_virtio_net():
    ports, servers = network_test.start_servers()
    data = blank(WORK / "vdata.img", 32)
    want = f"{zlib.crc32(network_test.BODY) & 0xFFFFFFFF:08x}"
    n = 10
    script = (f"echo s3-token-before > /home/s3-before.txt\npowertest cycles {n}\n"
              f"fetch http://10.0.2.2:{ports['http']}/data.bin\necho s3-token-after > /home/s3-after.txt\n"
              f"cat /home/s3-before.txt /home/s3-after.txt\necho autorun-done\n")
    try:
        g = autorun_guest("virtio", script, network=True, data_disk=data)
        with g:
            g.wait_for(r"vfs: /home is on the data disk", timeout=300, since=0)
            drive_cycles(g, n)
            g.wait_for(r"autorun-done", timeout=300)
            s = g.serial()
            no_lockdep(g)
    finally:
        for srv in servers:
            srv.shutdown()
    last = s.rfind("@@SUSPEND_RESUMED cycle=%d " % n)
    check(re.search(r"@@NET_UP ip=10\.0\.2\.15", s[last:]), "no DHCP lease after the last resume")
    check(re.search(rf"fetch: 60000 body bytes in \d+ ms, crc32 {want}", s), "fetch failed")
    check(re.search(r"^s3-token-before\s*$", s[last:], re.M) and re.search(r"^s3-token-after\s*$", s[last:], re.M),
          "the files on the data disk were not read back after the cycles")
    check_resumes(s, n)
    return f"{n} cycles on virtio-net + virtio-blk: DHCP after resume, HTTP fetch crc {want}, /home on the data disk writable"


@scenario
def s3_seabios():
    if env.iommu_enabled():
        # merge with 2.0a: the IOMMU lane runs on q35, whose S3 path through
        # SeaBIOS this scenario was not written for (it is the pc machine's)
        return "SKIP on the IOMMU lane (q35): SeaBIOS S3 is covered on the pc machine"
    n = 10
    g = autorun_guest("seabios", f"powertest cycles {n}\necho autorun-done\n", firmware="bios")
    with g:
        drive_cycles(g, n)
        g.wait_for(r"autorun-done", timeout=120)
        s = g.serial()
        no_lockdep(g)
    r = check_resumes(s, n)
    check("firmware BIOS" in s, "not a BIOS boot")
    vec = re.search(r"waking vector 0x(\w+)", s)
    return f"{n} cycles through SeaBIOS's S3 resume path (waking vector 0x{vec.group(1)}), {r[-1][1]} AP(s) restarted each time"


# ---- entry points in the desktop ------------------------------------------------

@scenario
def s3_desktop_entry_points():
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from interaction_test import Desktop
    import imgdiff
    img = env.BUILD / "test" / "aurora.img"
    g = Guest(img, extra=S3, keep_dir=OUT / "power-desktop", name="pdesk")
    done = []
    with g:
        d = Desktop(g)
        d.boot()
        time.sleep(0.5)
        g.key("ret")  # Welcome
        time.sleep(0.5)
        d.open_app("Terminal")
        # Off the dock (its tooltip appears after a hover delay) onto empty
        # desktop, so the before/after screenshots differ only by intent.
        d.move_to(900, 600)
        g.wait_for(r"@@CURSOR x=900 y=600", timeout=20, since=0)

        def one_cycle(trigger, label):
            seen = len(g.events)
            since = g.mark()
            trigger()
            idx, _ = g.wait_event("SUSPEND", timeout=120, after=seen)
            g.command("system_wakeup")
            g.wait_event("WAKEUP", timeout=60, after=idx + 1)
            g.wait_for(r"@@SUSPEND_RESUMED cycle=\d+ aps=\d+ parked=\d+ pci=\d+ errors=0", timeout=120, since=since)
            g.wait_for(r"@@DISPLAY_RESUMED", timeout=60, since=since)
            done.append(label)

        # 1. Terminal: systemctl suspend (a program; prints after resume)
        before = OUT / "power-desktop-before.ppm"
        time.sleep(1.0)
        g.screendump_ppm(before)
        mark = g.mark()
        one_cycle(lambda: g.type_text("systemctl suspend\n"), "systemctl suspend")
        # 2.0c: the Terminal may print this before or after the display
        # server reports its own resume; look from before the cycle.
        g.wait_for(r"@@TERM systemctl: resumed", timeout=60, since=mark)
        # The screen came back: compare outside the menu bar (clock) and the
        # terminal (it printed lines meanwhile).
        time.sleep(1.0)
        after = OUT / "power-desktop-after.ppm"
        g.screendump_ppm(after)
        a, b = imgdiff.read_ppm(before), imgdiff.read_ppm(after)
        tw = d.window("Terminal")
        mask = [(0, 0, a.w, 30), (tw["x"] - 20, tw["y"] - 20, tw["w"] + 40, tw["h"] + 40)]
        bad, total, worst = imgdiff.diff(a, b, mask=mask)
        check(bad == 0, f"{bad} of {total} pixels differ outside the Terminal and the menu bar after resume")
        # 2. Terminal built-in `sleep`
        one_cycle(lambda: g.type_text("sleep\n"), "Terminal sleep")
        d.terminal("echo ps2-after-s3-OK", r"@@TERM ps2-after-s3-OK")
        # 3. Aurora menu > Sleep (mouse)
        text = g.serial()
        mb = re.findall(r"@@MENUBAR aurora_x=(\d+) app_x=(\d+)", text)[-1]

        def menu_sleep():
            since = g.mark()
            d.click(int(mb[0]), 12)
            mm = g.wait_for(r"@@MENU open=aurora x=(\d+) y=(\d+) w=(\d+) h=(\d+)", timeout=20, since=since)
            mx, my = int(mm.group(1)), int(mm.group(2))
            d.click(mx + 40, my + 6 + 4 * 24 + 9 + 12)  # item 5 (after a separator): Sleep

        one_cycle(menu_sleep, "Aurora menu > Sleep")
        check("@@MENU_SLEEP" in g.serial(), "the menu item did not run")
        # 4. Settings > Display > Sleep (mouse); the Display tab is the 2nd
        since = g.mark()
        g.type_text("open settings\n")
        d.wait_focus("Settings", since, timeout=30)
        w = d.window("Settings")
        # tabs: eight of 84 px since 2.1 (1.6: seven; 0.7: five of 100) centred in the
        # content area, y 12..38; Display is the second
        cw = w["w"]
        tab_x = (cw - 8 * 84) // 2 + 84 + 42  # eight tabs since 2.1 (Bluetooth)
        d.click(*d.content_point("Settings", tab_x, 25))
        g.wait_for(r"@@SETTINGS tab=Display", timeout=20)
        time.sleep(0.5)
        one_cycle(lambda: d.click(*d.content_point("Settings", 284 + 60, 224 + 14)), "Settings > Sleep")
        check("@@SETTINGS_SLEEP" in g.serial(), "the Settings button did not run")
        # PS/2 mouse after resume: the cursor still follows
        c0 = [m for m in re.finditer(r"@@CURSOR x=(\d+) y=(\d+)", g.serial())][-1]
        g.mouse_move(-30, 20)
        c1 = g.wait_for(r"@@CURSOR x=(\d+) y=(\d+)", timeout=20)
        check(int(c1.group(1)) < int(c0.group(1)), "the PS/2 mouse does not move the cursor after resume")
        d.cursor = (int(c1.group(1)), int(c1.group(2)))
        no_lockdep(g)
        s = g.serial()
    check_resumes(s, 4)
    return ("suspended from " + ", ".join(done) + "; screen identical outside the Terminal after resume; PS/2 "
            "keyboard and mouse work after resume")


# ---- battery, lid, power button, backlight, P-states -----------------------------

def ssdt_guest(name, script, **kw):
    g = autorun_guest(name, script, extra=["-S", "-device", "pc-testdev", "-acpitable", "file=ssdt.aml"], **kw)
    (g.tmp / "ssdt.aml").write_bytes(ssdt_power.build())  # QEMU's cwd: a path without ':'
    return g


@scenario
def battery_lid_button():
    script = ("powertest status\necho autorun-ready\npowertest events 600 0 \"lid open\"\n"
              "echo button=suspend > /dev/power\necho backlight=40 > /dev/power\necho cpufreq=powersave > /dev/power\n"
              "cat /dev/powerinfo\npowertest status\necho autorun-done\n")
    g = ssdt_guest("battery", script)
    out = []
    with g:
        g.hmp("o /b 0xe0 0x07")  # lid open, AC online, battery present
        g.hmp("o /b 0xe1 0x50")  # 80 %
        g.hmp("o /b 0xe2 0x01")  # charging
        g.command("cont")
        m = g.wait_for(r"@@ACPI_DEVICES batteries=(\d) lid=(\d) ac=(\d) backlight=(\d) pss=(\d)", timeout=300, since=0)
        check(m.groups() == ("1", "1", "1", "1", "1"), f"devices from the SSDT: {m.groups()}")
        st = g.wait_for(r"@@PT_STATUS batteries=1 present=1 pct=(\d+) state=(\d+) .*ac=1/(\d) lid=1/(\d) "
                        r"backlight=1/(\d+) .*model=(\S+)", timeout=300, since=0)
        check(st.groups() == ("80", "2", "1", "1", "100", "AURORA-BAT"), f"initial status {st.groups()}")
        out.append("battery 80% charging, AC online, lid open (_BIX/_BST/_PSR/_LID)")
        g.wait_for(r"@@MENUBAR_POWER battery=1 pct=80 state=2 ac=1", timeout=60, since=0)
        g.wait_for(r"@@PT_LISTENING", timeout=120, since=0)
        # battery level and charge state change
        since = g.mark()
        g.hmp("o /b 0xe1 0x4b")
        g.hmp("o /b 0xe2 0x00")
        g.wait_for(r"@@PT_EVENT battery \\_SB_\.BAT0 pct=75 state=idle", timeout=30, since=since)
        g.wait_for(r"@@MENUBAR_POWER battery=1 pct=75 state=0 ac=1", timeout=30, since=since)
        # unplug AC
        g.hmp("o /b 0xe0 0x05")
        g.wait_for(r"@@PT_EVENT ac offline", timeout=30, since=since)
        g.wait_for(r"@@PT_EVENT battery \\_SB_\.BAT0 pct=75 state=discharging", timeout=30, since=since)
        out.append("level, charge-state and AC changes delivered as events and shown in the menu bar")
        # lid close -> suspend (default policy), open + wake
        seen = len(g.events)
        g.hmp("o /b 0xe0 0x04")
        g.wait_for(r"@@PT_EVENT lid closed", timeout=30, since=since)
        idx, _ = g.wait_event("SUSPEND", timeout=60, after=seen)
        g.hmp("o /b 0xe0 0x05")
        g.command("system_wakeup")
        g.wait_for(r"@@PT_EVENT resume cycle=1", timeout=120, since=since)
        g.wait_for(r"@@PT_EVENT lid open", timeout=60, since=since)
        out.append("lid close suspended the machine (policy lid=suspend), lid open reported after wake")
        g.wait_for(r"@@PT_EVENTS_DONE", timeout=60, since=since)
        # power button with button=suspend
        g.wait_for(r"@@POWER_EVENT seq=\d+ policy button=suspend", timeout=60, since=since)
        seen = len(g.events)
        g.command("system_powerdown")
        g.wait_for(r"@@POWER_EVENT seq=\d+ button power", timeout=30, since=since)
        idx, _ = g.wait_event("SUSPEND", timeout=60, after=seen)
        g.command("system_wakeup")
        g.wait_for(r"@@SUSPEND_RESUMED cycle=2 ", timeout=120, since=since)
        out.append("power button (fixed event) suspended the machine with button=suspend")
        g.wait_for(r"autorun-done", timeout=120, since=since)
        s = g.serial()
        latch = g.hmp("i /b 0xe3")
        no_lockdep(g)
    check(re.search(r"@@POWER_EVENT seq=\d+ backlight 40", s), "_BCM(40) not confirmed by _BQC")
    check(re.search(r"cpufreq mechanism=acpi .* current=2 policy=powersave", s), "P2 not selected")
    check("0x0c" in latch.lower(), f"the P-state control register (host view) is {latch!r}, want 0x0c")
    out.append("backlight _BCM(40) read back through _BQC; cpufreq P2 written through _PCT (host reads 0x0c)")
    return "; ".join(out)


@scenario
def gpe_notify():
    if env.iommu_enabled():
        # merge with 2.0a: PCI hot-plug through PIIX's GPE (bus pci.0) does not
        # exist on q35 (PCIe native hot-plug); covered on the pc machine
        return "SKIP on the IOMMU lane (q35): the PIIX hot-plug GPE exists only on the pc machine"
    g = autorun_guest("gpe", "echo autorun-ready\npowertest events 120 1\necho autorun-done\n")
    with g:
        g.wait_for(r"@@PT_LISTENING", timeout=300, since=0)
        g.command("device_add", driver="pci-testdev", id="hp1", bus="pci.0")
        m = g.wait_for(r"@@PT_EVENT notify (\S+) (0x\w+)", timeout=60)
        g.wait_for(r"autorun-done", timeout=60)
        s = g.serial()
        no_lockdep(g)
    check(re.search(r"@@ACPI_NOTIFY node=\\_SB_\.PCI0\.S\w+ value=0x1", s), "no bus-check Notify from _E01")
    return f"PCI hot-plug raised GPE 1; the DSDT's _E01 ran in the acpi task and Notify({m.group(1)}, {m.group(2)}) reached user space"


# ---- idle --------------------------------------------------------------------------

@scenario
def idle_residency():
    lines = []
    configs = [("hlt", [], "", SMP)]
    if SMP == 1:
        configs.append(("mwait", ["-cpu", "max,+monitor"], "idle=mwait", 1))
    for label, cpu, cmdline, smp in configs:
        g = autorun_guest(f"idle-{label}", "sleep 5\npowertest idle 20\necho autorun-done\n", cmdline=cmdline,
                          extra=cpu, smp=smp)
        with g:
            g.wait_for(r"autorun-done", timeout=400, since=0)
            s = g.serial()
            no_lockdep(g)
        m = re.search(r"@@CPUIDLE method=(\w+)", s)
        check(m and m.group(1) == label, f"{label}: idle method {m.group(1) if m else '?'}")
        rows = re.findall(r"@@PT_IDLE cpu=(\d+) method=(\w+) wall_ms=(\d+) idle_ms=(\d+) residency_permille=(\d+) "
                          r"wakeups=(\d+) wakeups_per_s_x10=(\d+)", s)
        check(len(rows) == smp, f"{label}: {len(rows)} CPU rows")
        for r in rows:
            check(int(r[4]) > 500, f"{label}: cpu {r[0]} idle only {int(r[4]) / 10:.1f}% of the time")
        lines.append(f"{label} at -smp {smp}: " + ", ".join(
            f"cpu{r[0]} {int(r[4]) / 10:.1f}% idle, {int(r[6]) / 10:.1f} wakeups/s" for r in rows))
        (OUT / f"power-idle-{label}-smp{smp}.txt").write_text("\n".join(",".join(r) for r in rows) + "\n")
    return "; ".join(lines) + " (QEMU TCG; watts need real hardware)"


ALL = [s3_100_cycles_devices, s3_virtio_net, s3_seabios, s3_desktop_entry_points, battery_lid_button, gpe_notify,
       idle_residency]


def dump_dsdt():
    """Saves the body of QEMU's own DSDT (pc machine, S3 enabled) as an AML
    fuzzer seed, read from guest memory with QMP pmemsave."""
    g = autorun_guest("dsdt", "echo autorun-done\n")
    with g:
        m = g.wait_for(r"@@ACPI_DSDT phys=0x(\w+) len=(\d+)", timeout=300, since=0)
        phys, n = int(m.group(1), 16), int(m.group(2))
        g.command("pmemsave", val=phys, size=n, filename="dsdt.bin")
        time.sleep(1)
        data = (g.tmp / "dsdt.bin").read_bytes()
    check(data[:4] == b"DSDT" and len(data) == n, "pmemsave did not return the DSDT")
    out = env.ROOT / "tools" / "fuzz" / "corpus" / "aml" / "qemu-pc-dsdt.aml"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(data[36:])
    print(f"{out}: {n - 36} bytes of AML from QEMU's DSDT at 0x{phys:x}")


def main():
    global CYCLES
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--cycles", type=int, default=100)
    ap.add_argument("--dump-dsdt", action="store_true", help="save QEMU's DSDT as a fuzzer seed and exit")
    a = ap.parse_args()
    CYCLES = a.cycles
    if a.dump_dsdt:
        WORK.mkdir(parents=True, exist_ok=True)
        dump_dsdt()
        return 0
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if a.only and fn.__name__.replace("_", "-") not in a.only:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"power: {ok}/{len(results)} passed (QEMU, {SMP} CPU(s))", flush=True)
    (OUT / f"power-smp{SMP}.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
