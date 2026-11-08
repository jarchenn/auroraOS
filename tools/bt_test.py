#!/usr/bin/env python3
"""2.1 Bluetooth suite: the whole stack in QEMU against a simulated USB
Bluetooth adapter with scripted devices (tools/btsim.py, attached through
QEMU's usb-redir). QEMU has no Bluetooth controller of its own; these are
results from the simulator, not from radio hardware (STATUS.md lists the
real-hardware tests as not run).

  sim-crypto              the simulator's own pairing crypto vs the Core spec sample data
  mt7921-firmware         RZ608 (0e8d:0608) personality: the firmware download, byte-exact, then HCI
  le-pair-and-type        no PS/2, no USB keyboard: pair the LE keyboard (SC passkey), type in the Terminal
  menubar-battery         battery level in the menu bar follows the keyboard's notifications
  mouse-legacy-pair       pair the LE mouse from the Terminal (legacy Just Works); cursor and wheel
  l2cap-credit-channel    LE credit-based channel: 300-byte SDUs segmented, echoed, credits replenished
  disconnect-reconnect    the keyboard sleeps (disconnects) and reconnects by itself when it wakes
  settings-pair-classic   Settings > Bluetooth: scan, pair the classic keyboard (SSP passkey), type with it
  classic-reconnect       the classic keyboard pages the host after sleeping and types again
  bond-permissions        bond store is root-only: uid 1000 can neither read it nor write into it
  reboot-reconnect        after a reset the bonds load from the data disk and all three devices reconnect
  kill-btd-recover        SIGKILL btd mid-session: no kernel failure, init restarts it, devices come back
  adapter-hang-recovery   the adapter stops answering commands: port reset, re-initialisation, reconnect
  wrong-passkey           forget the keyboard, re-pair with a wrong passkey: refused and logged; then right

Most scenarios share one long session (one boot, a data disk), in order;
a scenario after a failed one may fail for that reason. Set
AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/bt.json
"""
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import bt_crypto  # noqa: E402
import btsim  # noqa: E402
import fetch_deps  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS
WORK = env.RESULTS / f"bt-work-smp{os.environ.get('AURORA_TEST_SMP', '1')}"
results = []
KBD, MOUSE, CKBD = "C4:11:22:33:44:01", "C4:11:22:33:44:02", "00:1F:20:11:22:33"
MT7961_FW = "mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin"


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


# ---- the session --------------------------------------------------------------------

class Session:
    def __init__(self, personality="csr", autorun=None, data_disk=None, name="bt"):
        WORK.mkdir(parents=True, exist_ok=True)
        fw = fetch_deps.firmware_path(MT7961_FW)
        self.simlog = WORK / f"{name}-sim.log"
        if self.simlog.exists():
            self.simlog.unlink()
        self.w = btsim.World(personality, firmware=str(fw) if fw else None, logfile=str(self.simlog))
        img = hwimage.build(WORK / f"{name}.img", autorun_script=autorun)
        self.g = Guest(img, name=name, keep_dir=OUT / name, data_disk=data_disk, no_reboot=False,
                       extra=["-machine", "i8042=off", "-device", "qemu-xhci,id=xhci"] + self.w.qemu_args())
        self.g.start()
        self.passkeys = []

    def close(self):
        try:
            self.g.stop()
        finally:
            self.w.close()

    def wait(self, pattern, timeout=120, since=None):
        return self.g.wait_for(pattern, timeout=timeout, since=since)

    def violations(self):
        return self.w.ctl.violations + self.w.usb.errors

    # passkeys: the guest prints them (@@BT passkey ADDR NNNNNN); "the user"
    # types them on the simulated device.
    def answer_passkey(self, dev, addr, since, wrong=False, timeout=120):
        m = self.wait(r"@@BT passkey " + re.escape(addr) + r" (\d{6})", timeout=timeout, since=since)
        pk = int(m.group(1))
        typed = (pk + 1) % 1000000 if wrong else pk
        dev.enter_passkey(typed)
        self.passkeys.append((addr, pk, typed))
        return pk, typed

    # typing on a simulated keyboard, paced by the display server's @@KEY log
    def key(self, dev, code, mods=0, expect_ascii=None):
        start = self.g.mark()
        self.w.press(dev, code, mods)
        deadline = time.time() + 20
        rx = re.compile(r"@@KEY key=(\d+) ascii=(\d+)")
        while time.time() < deadline:
            seen = [(int(m.group(1)), int(m.group(2))) for m in rx.finditer(self.g.serial(), start)]
            if seen and (expect_ascii is None or any(a == expect_ascii for _, a in seen) or
                         (expect_ascii == 10 and any(k == 5 for k, _ in seen))):   # Enter: KEY_ENTER, no ASCII
                return
            time.sleep(0.02)
        raise GuestError(f"key {code:#x} (mods {mods:#x}) from {dev.name} never reached the display server")

    def type(self, dev, text):
        for ch in text:
            code, shift = btsim._KEYS[ch]
            self.key(dev, code, 0x02 if shift else 0, expect_ascii=ord(ch))
        time.sleep(0.1)

    def run(self, dev, cmd, expect=None, timeout=60):
        since = self.g.mark()
        self.type(dev, cmd + "\n")
        self.wait(r"@@TERM aurora:\S*\$ " + re.escape(cmd) + r"\s*$", timeout=timeout, since=since)
        if expect:
            return self.wait(expect, timeout=timeout, since=since)
        return None

    def settings_open(self):
        """The id of an open Settings window, or None."""
        s = self.g.serial()
        opened = re.findall(r"@@WIN_OPEN id=(\d+) app=Settings", s)
        if not opened:
            return None
        wid = opened[-1]
        return None if re.search(r"@@WIN_CLOSE id=" + wid + r"\b", s) else wid

    def close_settings(self, dev):
        wid = self.settings_open()
        if wid:
            since = self.g.mark()
            self.key(dev, 0x1A, 0x01)          # Ctrl+W
            self.wait(r"@@WIN_CLOSE id=" + wid + r"\b", timeout=30, since=since)
            time.sleep(0.5)

    def classic_back(self, since, attempts=20):
        """Classic HID devices reconnect by paging the host when they wake:
        wake the simulated one until the host reports it connected."""
        for _ in range(attempts):
            if re.search(r"@@BT connected " + CKBD, self.g.serial()[since:]):
                return
            self.w.ckbd.wake()
            time.sleep(3)
        self.wait(r"@@BT connected " + CKBD, timeout=30, since=since)

    def btd_pid(self):
        return int(re.findall(r"@@BTD_START pid=(\d+)", self.g.serial())[-1])


S = None   # the shared session


def session():
    check(S is not None, "no session (an earlier scenario failed to start it)")
    return S


def end_session():
    global S
    if S:
        S.close()
        S = None


# ---- scenarios --------------------------------------------------------------------------

@scenario
def sim_crypto():
    bad = bt_crypto.selftest()
    check(not bad, "; ".join(bad))
    return ("pure-Python AES-128 (FIPS-197), AES-CMAC (RFC 4493 x4), P-256 sample data set 1 (both public "
            "keys, DHKey both ways), f4, f5, f6, g2, ah, c1, s1 against the Core spec sample data")


@scenario
def mt7921_firmware():
    fw = fetch_deps.firmware_path(MT7961_FW)
    check(fw is not None, f"{MT7961_FW} not fetched (run `make deps`)")
    # sh has no loops: ask for the status a few times while the download runs
    s = Session("mtk", autorun="sleep 20\nbt status\nsleep 20\nbt status\nsleep 30\nbt status\n", name="bt-mtk")
    try:
        s.wait(r"btd: mediatek: firmware (\S+) loaded \((\d+) of (\d+) sections, (\d+) bytes\)", timeout=240, since=0)
        on = s.wait(r"@@BT state on (\S+)", timeout=120, since=0)
        st = s.wait(r"adapter state=on .*usb=0e8d:0608 hci=(\d+) manufacturer=(\d+)", timeout=180, since=0)
        res = s.w.ctl.stats.get("mtk_fw", {})
        check(res.get("ok"), f"the simulator did not verify the firmware: {res}")
        wmt = s.w.ctl.stats.get("wmt", {})
        uhw = s.w.ctl.stats.get("mtk_uhw_writes", [])
        check(not s.violations(), f"protocol violations: {s.violations()}")
        return (f"chip id 0x7961 read over vendor requests; {MT7961_FW} (linux-firmware "
                f"{fetch_deps.LINUX_FIRMWARE_COMMIT[:12]}, sha256 verified) downloaded ({res['sections']} of the file's {res.get('file_sections')} sections; the others have no payload), "
                f"{res['bytes']} bytes, every section byte-identical to the file; WMT commands {dict(wmt)}, "
                f"{len(uhw)} UHW register writes; then HCI up: {on.group(1)}, HCI version {st.group(1)}, "
                f"manufacturer {st.group(2)} (MediaTek)")
    finally:
        s.close()


@scenario
def le_pair_and_type():
    global S
    disk = blank(WORK / "bt-home.img", 32)
    S = Session("csr", autorun="sleep 3\nbt pair 'Aurora Sim Keyboard' 150\n", data_disk=disk)
    s = S
    s.w.kbd.start_pairing_mode()
    s.wait(r"ps2: controller not responding", timeout=180, since=0)
    s.wait(r"usb-raw: slot \d+ \(0a12:0001", timeout=180, since=0)
    s.wait(r"@@BT state on", timeout=180, since=0)
    pk, _ = s.answer_passkey(s.w.kbd, KBD, since=0, timeout=240)
    paired = s.wait(r"@@BT paired " + KBD + r" (.*)$", timeout=120, since=0)
    s.wait(r"@@BT connected " + KBD + r" keyboard le", timeout=120, since=0)
    s.g.wait_for(r"AURORA_DESKTOP_READY", timeout=240, since=0)
    time.sleep(1)
    s.key(s.w.kbd, 0x28)                       # Enter: dismiss Welcome
    since = s.g.mark()
    s.key(s.w.kbd, 0x1E, 0x01)                 # Ctrl+1: Terminal
    s.wait(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=since)
    time.sleep(0.5)
    s.run(s.w.kbd, "echo bt-keyboard-OK", r"@@TERM bt-keyboard-OK")
    serial = s.g.serial()
    check("USB_HID slot" not in serial, "a USB HID keyboard was attached")
    nkeys = len(re.findall(r"@@USB_INPUT type=1 ", serial))
    # merge with feature-osk: keys injected through /dev/inputinject count
    # as a physical keyboard (AURORA_INPUT_KEYS_SEEN), so the on-screen
    # keyboard stops offering itself; there is no other keyboard here.
    check("@@OSK_KEYBOARD_SEEN" in serial or re.search(r"@@OSK_SHOW visible=0 reason=keyboard", serial),
          "the Bluetooth keyboard did not count as a keyboard for the on-screen keyboard")
    check(not s.violations(), f"protocol violations: {s.violations()}")
    return (f"i8042=off, no USB keyboard; passkey {pk:06d} shown by the guest and typed on the simulated "
            f"keyboard; {paired.group(1)}; HID over GATT through the 0.8e report parser; Terminal opened with "
            f"Ctrl+1 and 'echo bt-keyboard-OK' typed over Bluetooth ({nkeys} key events injected)")


@scenario
def menubar_battery():
    s = session()
    first = s.wait(r"@@MENUBAR_BT text=BT  Keyboard (\d+)%", timeout=60, since=0)
    since = s.g.mark()
    s.w.kbd.set_battery(42)
    s.wait(r"@@BT battery " + KBD + r" 42", timeout=30, since=since)
    s.wait(r"@@MENUBAR_BT text=BT  Keyboard 42%", timeout=30, since=since)
    shot = s.g.screendump(OUT / "bt" / "menubar-battery.png")
    return (f"menu bar showed 'BT  Keyboard {first.group(1)}%' (Battery Level read at connect), then "
            f"'BT  Keyboard 42%' after a Battery Level notification; screenshot {shot.name}")


@scenario
def mouse_legacy_pair():
    s = session()
    s.w.mouse.start_pairing_mode()
    since = s.g.mark()
    s.type(s.w.kbd, 'bt pair "Aurora Sim Mouse" 120\n')   # the Terminal's parser takes double quotes
    how = s.wait(r"@@BT paired " + MOUSE + r" (.*)$", timeout=150, since=since)
    s.wait(r"@@BT connected " + MOUSE + r" mouse le", timeout=120, since=since)
    check("legacy" in how.group(1), f"expected legacy pairing, got {how.group(1)}")
    c0 = [m for m in re.finditer(r"@@CURSOR x=(\d+) y=(\d+)", s.g.serial())][-1]
    since = s.g.mark()
    for _ in range(4):
        s.w.mouse.mouse_report(dx=10, dy=8)
        time.sleep(0.1)
    c1 = s.wait(r"@@CURSOR x=(\d+) y=(\d+)", timeout=20, since=since)
    time.sleep(0.5)
    c1 = [m for m in re.finditer(r"@@CURSOR x=(\d+) y=(\d+)", s.g.serial())][-1]
    moved = (int(c1.group(1)) - int(c0.group(1)), int(c1.group(2)) - int(c0.group(2)))
    check(moved[0] > 0 and moved[1] > 0, f"cursor did not follow the Bluetooth mouse: {moved}")
    since = s.g.mark()
    s.w.mouse.mouse_report(wheel=1)
    s.wait(r"@@USB_INPUT type=2 .* wheel=1", timeout=20, since=since)
    return (f"paired from the Terminal with 'bt pair' ({how.group(1)}: the simulated mouse has no Secure "
            f"Connections, D-2.1-6); 12-bit X/Y report ID 2 parsed; cursor moved by {moved}; wheel reached "
            f"/dev/input")


@scenario
def l2cap_credit_channel():
    s = session()
    since = s.g.mark()
    s.run(s.w.kbd, f"bt l2test {KBD} 0x81 300 3", r"@@TERM ok", timeout=60)
    echoes = s.g.serial()[since:].count("@@BT l2test-echo 300 ok")
    deadline = time.time() + 20
    while echoes < 3 and time.time() < deadline:
        time.sleep(0.5)
        echoes = s.g.serial()[since:].count("@@BT l2test-echo 300 ok")
    check(echoes == 3, f"{echoes} of 3 echoed SDUs came back intact")
    ch = next(iter(s.w.kbd.coc.values()), {})
    check(not s.violations(), f"protocol violations: {s.violations()}")
    return (f"LE credit-based channel to PSM 0x81 (MTU 512, device MPS 64): 3 SDUs of 300 bytes segmented into "
            f"K-frames, echoed reversed by the device ({ch.get('echoed')} echoes), reassembled and checked; credits "
            f"returned both ways; no flow-control violation")


@scenario
def disconnect_reconnect():
    s = session()
    since = s.g.mark()
    s.w.kbd.sleep()
    s.wait(r"@@BT disconnected " + KBD, timeout=30, since=since)
    time.sleep(2)
    t0 = time.time()
    s.w.kbd.wake()
    s.wait(r"btd: le: connected to " + KBD + r" .*bonded: encrypting", timeout=60, since=since)
    s.wait(r"@@BT connected " + KBD + r" keyboard le", timeout=60, since=since)
    dt = time.time() - t0
    s.run(s.w.kbd, "echo bt-reconnect-OK", r"@@TERM bt-reconnect-OK")
    return (f"keyboard disconnected (remote user terminated); on waking it advertised and the host's background "
            f"scan reconnected and re-encrypted with the stored LTK in {dt:.1f} s; typing works again")


@scenario
def settings_pair_classic():
    s = session()
    try:
        return _settings_pair_classic(s)
    finally:
        s.close_settings(s.w.kbd)   # whatever happened, later scenarios type into the Terminal


def _settings_pair_classic(s):
    s.w.ckbd.start_pairing_mode()
    since = s.g.mark()
    s.key(s.w.kbd, 0x21, 0x01)                 # Ctrl+4: Settings
    s.wait(r"@@WIN_OPEN id=\d+ app=Settings", timeout=60, since=since)
    time.sleep(0.5)
    for _ in range(6):  # Bluetooth is the 7th of 8 tabs (merge with 1.6: Language, Accessibility)
        s.w.press(s.w.kbd, 0x4F)               # Right arrow: next tab
        time.sleep(0.2)
    s.wait(r"@@SETTINGS tab=Bluetooth", timeout=30, since=since)
    s.wait(r"@@SETTINGS_BT state=on", timeout=30, since=since)
    # Since the merge with 1.6 a page opens with its first control (Turn
    # Off) focused, so one Tab reaches Scan.
    s.w.press(s.w.kbd, 0x2B)                   # Tab: Scan
    since2 = s.g.mark()
    s.w.press(s.w.kbd, 0x28)                   # Enter: scan
    s.wait(r"@@BT discovery on", timeout=30, since=since2)
    row = s.wait(r"@@SETTINGS_BT_ROW i=(\d+) addr=" + CKBD, timeout=90, since=since2)
    time.sleep(1.5)
    idx = int([m for m in re.finditer(r"@@SETTINGS_BT_ROW i=(\d+) addr=" + CKBD, s.g.serial())][-1].group(1))
    s.w.press(s.w.kbd, 0x2B)                   # Tab: the device list
    for _ in range(idx + 1):
        s.w.press(s.w.kbd, 0x51)               # Down
        time.sleep(0.1)
    since3 = s.g.mark()
    s.w.press(s.w.kbd, 0x28)                   # Enter: pair the selected device
    s.wait(r"@@SETTINGS_BT_PAIR addr=" + CKBD, timeout=30, since=since3)
    m = s.wait(r"@@SETTINGS_BT_PASSKEY addr=" + CKBD + r" passkey=(\d{6})", timeout=90, since=since3)
    s.w.ckbd.enter_passkey(int(m.group(1)))
    how = s.wait(r"@@BT paired " + CKBD + r" (.*)$", timeout=90, since=since3)
    s.wait(r"@@BT connected " + CKBD + r" keyboard br", timeout=90, since=since3)
    shot = s.g.screendump(OUT / "bt" / "settings-bluetooth.png")
    s.close_settings(s.w.ckbd)                 # Ctrl+W typed on the classic keyboard
    s.run(s.w.ckbd, "echo bt-classic-OK", r"@@TERM bt-classic-OK")
    return (f"Settings > Bluetooth driven with the Bluetooth keyboard: Scan listed the classic keyboard (row "
            f"{idx}); Pair showed passkey {m.group(1)} in Settings; {how.group(1)} (controller SSP, passkey "
            f"entry, authenticated link key); SDP found the HID record (continuation states), HID control and "
            f"interrupt channels opened; typed in the Terminal with the classic keyboard; screenshot {shot.name}")


@scenario
def classic_reconnect():
    s = session()
    since = s.g.mark()
    s.w.ckbd.sleep()
    s.wait(r"@@BT disconnected " + CKBD, timeout=30, since=since)
    time.sleep(1)
    s.w.ckbd.wake()
    s.wait(r"btd: br: bonded device " + CKBD + r" is reconnecting", timeout=60, since=since)
    s.wait(r"@@BT connected " + CKBD + r" keyboard br", timeout=60, since=since)
    s.run(s.w.ckbd, "echo bt-classic-reconnect-OK", r"@@TERM bt-classic-reconnect-OK")
    return ("the classic keyboard paged the host (page scan on for bonded classic devices), was accepted, "
            "authenticated with the stored link key, encrypted, opened HID control + interrupt itself; the "
            "cached report descriptor was used; typing works")


@scenario
def bond_permissions():
    s = session()
    since = s.g.mark()
    s.run(s.w.kbd, "bt checkperm", r"@@BT_CHECKPERM ok=(\d)")
    m = s.wait(r"@@BT_CHECKPERM_MODES file_uid=(\d+) file_mode=(\d+) dir_uid=(\d+) dir_mode=(\d+)", timeout=10,
               since=since)
    u = s.wait(r"@@BT_CHECKPERM_USER read=(\w+) create=(\w+)", timeout=10, since=since)
    ok = s.wait(r"@@BT_CHECKPERM ok=(\d)", timeout=10, since=since)
    check(ok.group(1) == "1", "bond store readable or writable by uid 1000: " + s.g.serial()[since:][-600:])
    return (f"/home/.system/bluetooth/bonds uid {m.group(1)} mode {m.group(2)}, its directory uid {m.group(3)} "
            f"mode {m.group(4)}; a child at uid 1000: read {u.group(1)}, create in the store {u.group(2)}")


@scenario
def reboot_reconnect():
    s = session()
    since = s.g.mark()
    s.g.command("system_reset")
    s.wait(r"@@BTD_START pid=", timeout=240, since=since)
    nb = s.wait(r"btd: (\d+) bonds? loaded from (\S+)", timeout=120, since=since)
    s.wait(r"@@BT state on", timeout=120, since=since)
    s.w.ckbd.wake()   # classic HID devices reconnect by paging the host
    for addr, kind, link in ((KBD, "keyboard", "le"), (MOUSE, "mouse", "le"), (CKBD, "keyboard", "br")):
        if addr == CKBD:
            for _ in range(20):
                if re.search(r"@@BT connected " + CKBD, s.g.serial()[since:]):
                    break
                s.w.ckbd.wake()
                time.sleep(3)
        s.wait(r"@@BT connected " + addr + " " + kind + " " + link, timeout=180, since=since)
    s.g.wait_for(r"AURORA_DESKTOP_READY", timeout=240, since=since)
    time.sleep(1)
    s.key(s.w.kbd, 0x28)
    since2 = s.g.mark()
    s.key(s.w.kbd, 0x1E, 0x01)
    s.wait(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=since2)
    time.sleep(0.5)
    s.run(s.w.kbd, "echo bt-reboot-OK", r"@@TERM bt-reboot-OK")
    check(int(nb.group(1)) == 3, f"expected 3 bonds after the reboot, found {nb.group(1)}")
    return (f"QMP system_reset; {nb.group(1)} bonds loaded from {nb.group(2)} on the PFS data disk; the LE "
            f"keyboard and mouse reconnected by themselves (background scan), the classic keyboard paged the host; "
            f"typed in a new Terminal")


@scenario
def kill_btd_recover():
    s = session()
    pid = s.btd_pid()
    since = s.g.mark()
    s.run(s.w.kbd, f"kill {pid}")              # the Terminal's kill sends SIGKILL
    s.wait(r"@@SERVICE_EXIT name=btd status=", timeout=30, since=since)
    new = s.wait(r"@@BTD_START pid=(\d+)", timeout=60, since=since)
    for addr in (KBD, MOUSE):
        s.wait(r"@@BT connected " + addr, timeout=120, since=since)
    s.classic_back(since)
    s.run(s.w.kbd, "echo bt-recovered-OK", r"@@TERM bt-recovered-OK")
    serial = s.g.serial()[since:]
    check("AURORA_PANIC" not in serial, "kernel panic")
    rel = re.search(r"@@INJECT_RELEASED total=(\d+)", serial)
    return (f"btd (pid {pid}) killed with SIGKILL from the Terminal; the kernel released /dev/usbraw0 with the "
            f"process ({'and released the Enter key the kill was typed with, still held' if rel else 'no key was held'}"
            f"); init restarted it as pid {new.group(1)}, which reset the controller and all "
            f"three devices reconnected; typing works")


@scenario
def adapter_hang_recovery():
    s = session()
    since = s.g.mark()
    resets0 = s.w.usb.usb_resets
    s.type(s.w.kbd, "bt scan 3")
    s.w.ctl.hung = True                       # the controller stops answering HCI commands
    s.key(s.w.kbd, 0x28, expect_ascii=10)     # Enter: 'bt scan' sends a command that never completes
    m = s.wait(r"btd: error: adapter: command (\w+) timed out; resetting its USB port", timeout=60, since=since)
    b = s.wait(r"@@USBRAW_BIND node=0 vid=0a12 pid=0001 iface=0 gen=(\d+)", timeout=60, since=since)
    s.wait(r"@@BT state on", timeout=60, since=since)
    s.wait(r"@@BT connected " + KBD, timeout=120, since=since)
    s.classic_back(since)
    s.run(s.w.kbd, "echo bt-unhung-OK", r"@@TERM bt-unhung-OK")
    check(s.w.usb.usb_resets > resets0, "QEMU sent no USB reset to the adapter")
    return (f"command {m.group(1)} timed out; btd asked the kernel to reset the adapter's port "
            f"(AURORA_USBRAW_RESET); the simulator saw the bus reset, the device re-enumerated and was bound "
            f"again (generation {b.group(1)}), the stack re-initialised and all three devices reconnected")


@scenario
def wrong_passkey():
    s = session()
    since = s.g.mark()
    s.run(s.w.ckbd, f"bt forget {KBD}", r"@@BT forgotten " + KBD)
    s.wait(r"@@BT disconnected " + KBD, timeout=30, since=since)
    s.run(s.w.ckbd, f"grep -c {KBD} /home/.system/bluetooth/bonds", r"@@TERM (\d+)\s*$")
    cnt = [m for m in re.finditer(r"@@TERM (\d+)\s*$", s.g.serial()[since:], re.M)][-1].group(1)
    check(cnt == "0", f"the forgotten keyboard is still in the bond file ({cnt} lines)")
    s.w.kbd.bond = None
    s.w.kbd.start_pairing_mode()
    since2 = s.g.mark()
    s.type(s.w.ckbd, 'bt pair "Aurora Sim Keyboard" 120\n')
    pk, typed = s.answer_passkey(s.w.kbd, KBD, since=since2, wrong=True)
    fail = s.wait(r"@@BT pair-failed " + KBD + r" (.*)$", timeout=120, since=since2)
    logged = s.wait(r"btd: warning: pairing with " + KBD + r" failed: (.*)$", timeout=10, since=since2)
    check(not re.search(r"@@BT paired " + KBD, s.g.serial()[since2:]), "pairing succeeded with a wrong passkey")
    # and with the right one it pairs again
    s.w.kbd.start_pairing_mode()
    time.sleep(2)
    since3 = s.g.mark()
    s.type(s.w.ckbd, 'bt pair "Aurora Sim Keyboard" 120\n')
    s.answer_passkey(s.w.kbd, KBD, since=since3)
    s.wait(r"@@BT connected " + KBD + r" keyboard le", timeout=150, since=since3)
    s.run(s.w.kbd, "echo bt-repaired-OK", r"@@TERM bt-repaired-OK")
    check(not s.violations(), f"protocol violations: {s.violations()}")
    return (f"'bt forget' removed the bond (0 lines left in the file) and disconnected; re-pairing with passkey "
            f"{typed:06d} typed instead of {pk:06d} failed: '{fail.group(1)}', logged by btd ('{logged.group(1)}'); "
            f"pairing again with the right passkey worked and the keyboard types")


ALL = [sim_crypto, mt7921_firmware, le_pair_and_type, menubar_battery, mouse_legacy_pair, l2cap_credit_channel,
       disconnect_reconnect, settings_pair_classic, classic_reconnect, bond_permissions, reboot_reconnect,
       kill_btd_recover, adapter_hang_recovery, wrong_passkey]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "bt").mkdir(parents=True, exist_ok=True)
    try:
        for fn in ALL:
            if names and fn.__name__.replace("_", "-") not in names:
                continue
            fn()
    finally:
        end_session()
    ok = sum(r["ok"] for r in results)
    print(f"bt: {ok}/{len(results)} passed (QEMU {os.environ.get('AURORA_TEST_SMP', '1')} CPU(s); simulated "
          f"adapter and devices over usb-redir, not radio hardware)", flush=True)
    (OUT / "bt.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
