#!/usr/bin/env python3
"""On-screen keyboard acceptance (D-OSK-*), in QEMU with NO keyboard device.

Every guest here runs with `-machine i8042=off` (no PS/2 controller, so no
PS/2 keyboard or mouse) and a USB mouse on an xHCI controller as the only
input device; the harness's keyboard helpers are disabled. Everything is
typed by clicking the on-screen keyboard with the mouse.

  first-account     boot with `login` (the release login path): the OSK is
                    shown on the first-account screen because no keyboard
                    was seen; golden image of it; create the account
                    (name, password with Shift and '-', repeat), the
                    session starts; the OSK stays, above the dock, and
                    never takes the focus; Terminal from the dock:
                    `install --list`, `echo ... > file` + `cat`, Ctrl+C
                    kills `spin`, `sudo id` with the password; Notes:
                    text, Ctrl+S, a name in the save dialog, Enter; Shut
                    Down from the Aurora menu; the file written by echo
                    and the note are on the data disk (host PFS reader);
                    the release display server has no key-logging strings
  controls          Settings > Keyboard: Off hides it, the menu-bar button
                    shows it, Hide hides it, the Aurora menu entry shows
                    it, Always is remembered across a reboot (and shown
                    on the login screen); dark appearance golden image
  resolutions       every mode Settings > Display offers (800x600 ...
                    2560x1440), chosen with the OSK's arrow keys and Enter:
                    the OSK fits the screen above the dock, keys at least
                    28 px, no window under it
  usb-install       the user guide's "Setting up without a keyboard": live
                    image from a USB stick (with `login`), first account,
                    Terminal, `install --list`, `sudo install --yes nvme0`,
                    Shut Down; the NVMe disk boots (the copied test
                    kernel logs in as root there: the OSK is shown from
                    the menu-bar button and types in its Terminal)
  release-image     the release image (no test markers, no autologin):
                    its first-account screen's OSK matches the golden
                    image; the account is created by clicking; the
                    session shows the OSK above the dock (screenshots)
  boot-passphrase   1.7 encrypted /home (`crypt=new`): the kernel's
                    passphrase prompt shows its own keypad (D-OSK-6); the
                    new passphrase and its repeat are clicked in; after a
                    reboot the volume is unlocked by clicking (a wrong
                    passphrase first), the desktop starts

Set AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/osk-smpN.json,
screenshots in build/test-results/osk/. --update-goldens rewrites
tests/golden/osk-*.png (inspect them).
"""
import argparse
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
import imgdiff  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from upgrade_test import pfs_snapshot  # noqa: E402  (independent PFS reader)

OUT = env.RESULTS
SMP = os.environ.get("AURORA_TEST_SMP", "1")
SHOTS = OUT / f"osk-smp{SMP}"
WORK = env.BUILD / f"osk-work-smp{SMP}"
GOLDEN = env.ROOT / "tests" / "golden"
VERSION = re.search(r'^VERSION = "([^"]+)"', (env.ROOT / "tools/build.py").read_text(), re.M).group(1)
MIB = 1024 * 1024
TITLE_H = 30
UPDATE = False
results = []

# No keyboard at all: no i8042 (PS/2), and only a USB mouse.
NO_KEYBOARD = ["-machine", "i8042=off", "-device", "qemu-xhci,id=xhci", "-device", "usb-mouse,id=umouse,bus=xhci.0"]

PW = "Osk-Pass-17"  # Shift and '-' on the OSK

# US layout: character -> (set-1 scan code, Shift)
US = {}
for row, codes in (("`1234567890-=", [0x29] + list(range(0x02, 0x0E))),
                   ("qwertyuiop[]\\", list(range(0x10, 0x1C)) + [0x2B]),
                   ("asdfghjkl;'", list(range(0x1E, 0x29))),
                   ("zxcvbnm,./", list(range(0x2C, 0x36)))):
    for ch, sc in zip(row, codes):
        US[ch] = (sc, False)
for row, codes in (("~!@#$%^&*()_+", [0x29] + list(range(0x02, 0x0E))),
                   ("QWERTYUIOP{}|", list(range(0x10, 0x1C)) + [0x2B]),
                   ("ASDFGHJKL:\"", list(range(0x1E, 0x29))),
                   ("ZXCVBNM<>?", list(range(0x2C, 0x36)))):
    for ch, sc in zip(row, codes):
        US[ch] = (sc, True)
US[" "] = (0x39, False)
US["\n"] = (0x1C, False)
SC = {"shift": 0x2A, "ctrl": 0x1D, "alt": 0x38, "altgr": 0x138, "enter": 0x1C, "backspace": 0x0E, "tab": 0x0F,
      "esc": 0x01, "up": 0x148, "down": 0x150, "left": 0x14B, "right": 0x14D, "caps": 0x3A}


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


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


def blank(path, size):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        path.unlink()
    with open(path, "wb") as f:
        f.truncate(size)
    return path


def no_keyboard_guest(img, name, data_disk=None, extra=(), boot_disk=True, memory="512M"):
    g = Guest(img, data_disk=str(data_disk) if data_disk else None, keep_dir=SHOTS / name, name=f"osk-{name}",
              memory=memory, extra=NO_KEYBOARD + list(extra), boot_disk=boot_disk)

    def refuse(*a, **k):
        raise GuestError("this suite has no keyboard: everything is typed on the on-screen keyboard")
    g.key = refuse
    g.type_text = refuse
    return g


def no_lockdep(g):
    s = g.serial()
    check("LOCKDEP:" not in s and "AURORA_PANIC" not in s and "UBSAN:" not in s, "kernel report in the serial log")
    check(not re.search(r"@@USB_INPUT type=1 ", s), "a USB key record arrived (there is no keyboard)")


def wait_exit(g, timeout=120):
    deadline = time.time() + timeout
    while g.alive() and time.time() < deadline:
        time.sleep(0.3)
    check(not g.alive(), "the machine did not switch off")


# ---- mouse ---------------------------------------------------------------------------

class Desk:
    """The USB mouse, with positions from the display server's markers."""

    def __init__(self, g):
        self.g = g
        self.refresh()

    def refresh(self):
        text = self.g.serial()
        m = re.findall(r"@@CURSOR x=(\d+) y=(\d+)", text)
        self.cursor = (int(m[-1][0]), int(m[-1][1]))
        s = list(re.finditer(r"@@SCREEN w=(\d+) h=(\d+)", text))[-1]
        self.screen = (int(s.group(1)), int(s.group(2)))
        c = re.findall(r"@@CURSOR x=(\d+) y=(\d+)", text[s.start():])
        if c:
            self.cursor = (int(c[-1][0]), int(c[-1][1]))
        # a smaller mode clamps the cursor without a report
        self.cursor = (min(self.cursor[0], self.screen[0] - 1), min(self.cursor[1], self.screen[1] - 1))
        self.dock = {}
        for mm in re.finditer(r"@@DOCK_ITEM app=(\w+) x=(\d+) y=(\d+) w=(\d+) h=(\d+)", text[s.start():]):
            self.dock[mm.group(1)] = (int(mm.group(2)) + int(mm.group(4)) // 2, int(mm.group(3)) + int(mm.group(5)) // 2,
                                      int(mm.group(3)))
        mb = re.findall(r"@@MENUBAR aurora_x=(\d+)", text)
        self.aurora_x = int(mb[-1]) if mb else 40
        ob = re.findall(r"@@MENUBAR_OSK x=(\d+) y=(\d+)", text)
        self.osk_button = (int(ob[-1][0]), int(ob[-1][1])) if ob else None

    def move_to(self, x, y):
        x = max(0, min(self.screen[0] - 1, x))
        y = max(0, min(self.screen[1] - 1, y))
        dx, dy = x - self.cursor[0], y - self.cursor[1]
        if dx or dy:
            since = self.g.mark()
            self.g.mouse_move(dx, dy)
            self.g.wait_for(rf"@@CURSOR x={x} y={y}\b", timeout=20, since=since)
            self.cursor = (x, y)

    def press(self, x, y):
        self.move_to(x, y)
        since = self.g.mark()
        self.g.mouse_button(True)
        self.g.wait_for(rf"@@CLICK x={x} y={y}\b", timeout=15, since=since)
        return since

    def release(self):
        self.g.mouse_button(False)

    def click(self, x, y, settle=0.15):
        self.press(x, y)
        self.release()
        time.sleep(settle)

    def windows(self):
        wins = {}
        for m in re.finditer(r"@@WIN id=(\d+) app=(\w+) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) state=(\w+)", self.g.serial()):
            wins[int(m.group(1))] = (m.group(2), int(m.group(3)), int(m.group(4)), int(m.group(5)), int(m.group(6)),
                                     m.group(7))
        closed = {int(x) for x in re.findall(r"@@WIN_CLOSE id=(\d+)", self.g.serial())}
        return {k: v for k, v in wins.items() if k not in closed}

    def window(self, app):
        for wid, w in sorted(self.windows().items(), reverse=True):
            if w[0] == app:
                return {"id": wid, "x": w[1], "y": w[2], "w": w[3], "h": w[4], "state": w[5]}
        raise GuestError(f"no {app} window")

    def wait_focus(self, app, since, timeout=60):
        self.g.wait_for(rf"@@FOCUS id=\d+ app={app}\b", timeout=timeout, since=since)
        time.sleep(0.4)

    def menu_item(self, items, seps):
        """Clicks an Aurora menu item: `items` 24-px items and `seps` 9-px
        separators come before it."""
        since = self.g.mark()
        self.click(self.aurora_x, 12)
        mm = self.g.wait_for(r"@@MENU open=aurora x=(\d+) y=(\d+) w=(\d+) h=(\d+)", timeout=15, since=since)
        x, y = int(mm.group(1)), int(mm.group(2))
        self.click(x + 40, y + 6 + items * 24 + seps * 9 + 12)

    def park(self):
        self.move_to(self.screen[0] // 2, 40)


# ---- the on-screen keyboard -------------------------------------------------------------

class Osk:
    def __init__(self, desk):
        self.d = desk
        self.g = desk.g

    def layout(self):
        """(panel, {scan code: (x, y, w, h)}, hide) from the latest OSK report."""
        text = self.g.serial()
        last = list(re.finditer(r"@@OSK visible=(\d) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) mode=(\w+)", text))
        check(last, "no OSK report")
        m = last[-1]
        panel = tuple(int(m.group(i)) for i in range(2, 6))
        visible = m.group(1) == "1"
        keys = {}
        tail = text[m.end():]
        nxt = tail.find("@@OSK visible=")
        if nxt >= 0:
            tail = tail[:nxt]
        for k in re.finditer(r"@@OSK_KEY sc=([0-9a-f]+) x=(\d+) y=(\d+) w=(\d+) h=(\d+)", tail):
            sc = int(k.group(1), 16)
            if sc not in keys:  # the left Shift is listed first
                keys[sc] = tuple(int(k.group(i)) for i in range(2, 6))
        h = re.search(r"@@OSK_HIDE x=(\d+) y=(\d+)", tail)
        return visible, panel, keys, (int(h.group(1)), int(h.group(2))) if h else None

    def visible(self):
        return self.layout()[0]

    def tap(self, sc, expect_key=True):
        visible, _, keys, _ = self.layout()
        check(visible, "the OSK is not shown")
        x, y, _, _ = keys[sc]
        since = self.d.press(x, y)
        self.g.wait_for(r"@@OSK_TAP n=\d+", timeout=15, since=since)
        if expect_key:
            self.g.wait_for(r"@@KEY key=", timeout=15, since=since)
        self.d.release()
        time.sleep(0.08)
        return since

    def modifier(self, name, state="latched"):
        since = self.tap(SC[name], expect_key=False)
        self.g.wait_for(rf"@@OSK_MOD mod={name} state={state}", timeout=15, since=since)

    def type(self, text):
        for ch in text:
            sc, shift = US[ch]
            if shift:
                self.modifier("shift")
            since = self.tap(sc)
            if shift:
                self.g.wait_for(r"@@OSK_MOD mod=shift state=up", timeout=15, since=since)
        time.sleep(0.2)

    def chord(self, mod, ch):
        self.modifier(mod)
        since = self.tap(US[ch][0])
        self.g.wait_for(rf"@@OSK_MOD mod={mod} state=up", timeout=15, since=since)

    def key(self, name):
        self.tap(SC[name])

    def hide(self):
        _, _, _, h = self.layout()
        since = self.g.mark()
        self.d.click(*h)
        self.g.wait_for(r"@@OSK_SHOW visible=0 reason=user", timeout=15, since=since)


def terminal(osk, line, expect=None, timeout=60):
    since = osk.g.mark()
    osk.type(line + "\n")
    osk.g.wait_for(r"@@TERM \S+\$ " + re.escape(line) + r"\s*$", timeout=timeout, since=since)
    if expect:
        return osk.g.wait_for(expect, timeout=timeout, since=since)
    return None


def shot(g, name):
    path = SHOTS / f"{name}.ppm"
    g.screendump_ppm(path)
    img = imgdiff.read_ppm(path)
    imgdiff.write_png(SHOTS / f"{name}.png", img)
    path.unlink()
    return img


def golden(d, osk, name):
    """The OSK panel against tests/golden/<name>.png."""
    _, panel, _, _ = osk.layout()
    d.park()
    time.sleep(0.8)
    x, y, w, h = panel
    img = shot(d.g, name).crop(x, y, w, h)
    gpath = GOLDEN / f"{name}.png"
    if UPDATE:
        imgdiff.write_png(gpath, img)
        return f"{name}: golden written ({img.w}x{img.h})"
    check(gpath.exists(), f"golden image {gpath.name} missing (run with --update-goldens and inspect it)")
    want = imgdiff.read_png(gpath)
    bad, total, worst = imgdiff.diff(img, want, 8, ())
    imgdiff.write_png(SHOTS / f"{name}-region.png", img)
    check(bad <= max(64, total * 0.001), f"{name}: {bad} of {total} pixels differ from the golden image (max {worst})")
    return f"{name} {bad}/{total} px differ"


# The OSK's geometry, as user/gui/server/osk.c computes it (compute()); the
# release image has no markers, so its keys are found from this. The
# first-account scenario checks it against the test build's @@OSK_KEY.
OSK_ROWS = [
    [(0x29, 4)] + [(c, 4) for c in range(0x02, 0x0E)] + [(0x0E, 8)],
    [(0x0F, 6)] + [(c, 4) for c in range(0x10, 0x1C)] + [(0x2B, 6)],
    [(0x3A, 7)] + [(c, 4) for c in range(0x1E, 0x29)] + [(0x1C, 9)],
    [(0x2A, 8)] + [(c, 4) for c in range(0x2C, 0x36)] + [(0x153, 4), (0x148, 4), (0x36, 4)],
    [(0x01, 4), (0x1D, 5), (0x38, 5), (0x39, 29), (0x138, 5), (0x14B, 4), (0x150, 4), (0x14D, 4)],
]


def osk_geometry(sw, sh, session):
    q = max(7, min(16, (sw - 40) // 60))
    head, pad = 28, 8
    rh = max(32, min(min(4 * q, 56), (sh * 30 // 100 - head - pad) // 5))
    w, h = 60 * q + 2 * pad, head + 5 * rh + pad
    dock_y = sh - (52 + 2 * 10) - 8
    bottom = dock_y - 6 if session else sh - 6
    x, y = (sw - w) // 2, bottom - h
    keys = {}
    for r, row in enumerate(OSK_ROWS):
        kx = x + pad
        for sc, kq in row:
            keys.setdefault(sc, (kx + kq * q // 2, y + head + r * rh + rh // 2, kq * q, rh))
            kx += kq * q
    return (x, y, w, h), keys


def check_clear_of_osk(d, osk, where):
    """No window reaches into the keyboard (they all fit the work area)."""
    visible, panel, _, _ = osk.layout()
    check(visible, f"{where}: the OSK is hidden")
    px, py, pw, ph = panel
    check(px >= 0 and py >= 26 and px + pw <= d.screen[0] and py + ph <= d.screen[1],
          f"{where}: OSK {panel} is not on the {d.screen} screen")
    for wid, w in d.windows().items():
        app, x, y, ww, hh, st = w
        if st == "minimized":
            continue
        check(y + hh <= py, f"{where}: {app} window {(x, y, ww, hh)} reaches under the OSK at y={py}")


def settings_tab(d, name, index):
    """Clicks Settings tab `index` (84-px tabs centred in the window). The
    number of tabs is 7 here; a later release may add one (2.1's
    Bluetooth), so 8 and 9 are tried when the click lands elsewhere."""
    for ntabs in (7, 8, 9):
        w = d.window("Settings")
        since = d.g.mark()
        d.click(w["x"] + (w["w"] - ntabs * 84) // 2 + index * 84 + 42, w["y"] + TITLE_H + 25)
        m = d.g.wait_for(r"@@SETTINGS tab=(\w+)", timeout=15, since=since)
        if m.group(1) == name:
            time.sleep(0.4)
            return
    raise GuestError(f"Settings tab {name} not found")


def login_screen_ready(g, mode):
    g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
    g.wait_for(rf"@@LOGIN_SCREEN mode={mode} ", timeout=180, since=0)
    time.sleep(1.0)


def close_welcome(d):
    since = d.g.mark()
    w = d.window("Welcome")
    d.click(w["x"] + 20, w["y"] + 15)  # the close control
    d.g.wait_for(r"@@CLIENT_GONE app=Welcome ", timeout=30, since=since)


def open_from_dock(d, app):
    since = d.g.mark()
    x, y, _ = d.dock[app]
    d.click(x, y)
    d.g.wait_for(rf"@@WIN_OPEN id=\d+ app={app}|@@FOCUS id=\d+ app={app}", timeout=60, since=since)
    time.sleep(0.6)


def create_first_account(d, osk, user="alice", pw=PW):
    since = d.g.mark()
    osk.type(user + "\n")
    osk.type(pw + "\n")
    osk.type(pw + "\n")
    d.g.wait_for(rf"@@LOGIN user={user} ok=1 err=0", timeout=180, since=since)
    d.g.wait_for(rf"@@SESSION user={user} uid=1000 home=/home/{user} method=first-account", timeout=60, since=since)
    d.g.wait_for(r"@@WIN_OPEN id=\d+ app=Welcome", timeout=60, since=since)
    time.sleep(0.8)


# ---- scenarios --------------------------------------------------------------------------------

@scenario
def first_account():
    data = blank(WORK / "fa-home.img", 64 * MIB)
    nvme = blank(WORK / "fa-nvme.img", 256 * MIB)
    img = hwimage.build(WORK / "boot-login.img", cmdline="login")
    extra = ["-drive", f"file={nvme},format=raw,if=none,id=nv", "-device", "nvme,drive=nv,serial=OSKTEST1"]
    g = no_keyboard_guest(img, "first-account", data_disk=data, extra=extra)
    notes = []
    with g:
        login_screen_ready(g, "create")
        d = Desk(g)
        osk = Osk(d)
        s = g.serial()
        check(re.search(r"@@OSK_SHOW visible=1 reason=no-keyboard", s), "the OSK was not shown on the login screen")
        check("-machine" in g.cmdline and "i8042=off" in g.cmdline and not any("kbd" in a for a in g.cmdline),
              f"the guest has a keyboard device: {g.cmdline}")
        check_clear_of_osk(d, osk, "first-account screen")
        _, panel, keys, _ = osk.layout()
        gp, gk = osk_geometry(d.screen[0], d.screen[1], False)
        check(panel == gp and keys == gk, f"osk_geometry() differs from the server's layout: {panel} {gp}")
        notes.append("no keyboard device (i8042=off, USB mouse only); OSK shown on the first-account screen, "
                     "login window clear of it")
        notes.append(golden(d, osk, "osk-login-light"))
        g.screendump(SHOTS / "first-account-screen.png")
        # The first account, typed on the OSK.
        create_first_account(d, osk)
        focus_before = len(re.findall(r"@@FOCUS ", g.serial()))
        notes.append("first account alice created and logged in by clicking (password with Shift and '-')")
        s = g.serial()
        check(not re.search(r"@@OSK_SHOW visible=0", s), "the OSK went away in the session")
        vis, panel, keys, _ = osk.layout()
        d.refresh()
        check(vis and panel[1] + panel[3] <= d.dock["Terminal"][2], f"OSK {panel} is not above the dock")
        gp, gk = osk_geometry(d.screen[0], d.screen[1], True)
        check(panel == gp and keys == gk, f"osk_geometry() differs in the session: {panel} {gp}")
        close_welcome(d)
        open_from_dock(d, "Terminal")
        check_clear_of_osk(d, osk, "session with Terminal")
        # Clicking keys never moves the focus: from here on only the Terminal is focused.
        since_t = g.mark()
        m = terminal(osk, "install --list", r"@@TERM (nvme0) (\d+) |@@TERM install: .*")
        check(m.group(1) == "nvme0", f"install --list: {m.group(0)}")
        notes.append(f"install --list typed: nvme0 {m.group(2)} sectors")
        terminal(osk, "echo osk-typed-OK > osk.txt")
        terminal(osk, "cat osk.txt", r"@@TERM osk-typed-OK\s*$")
        notes.append("echo > file and cat typed on the OSK")
        since = g.mark()
        terminal(osk, "spin")
        g.wait_for(r"@@PROC_START pid=\d+ name=spin", timeout=20, since=since)
        time.sleep(1.0)
        osk.chord("ctrl", "c")
        g.wait_for(r"@@PROC_EXIT pid=\d+ name=spin status=2 reason=killed by SIGINT", timeout=20, since=since)
        notes.append("Ctrl+C (sticky Ctrl, then c) killed spin")
        since = g.mark()
        osk.type("sudo id\n")
        g.wait_for(r"@@PASSWORD_PROMPT pid=\d+ tty=1", timeout=60, since=since)
        osk.type(PW + "\n")
        g.wait_for(r"@@AUDIT stored=1 .*elevate ok method=sudo user=alice", timeout=60, since=since)
        g.wait_for(r"@@TERM uid=0\(root\)", timeout=30, since=since)
        check(PW not in "".join(re.findall(r"@@TERM .*", g.serial()[since:])), "the password was echoed")
        notes.append("sudo id with the password typed on the OSK: uid 0, password not echoed")
        seg = g.serial()[since_t:]
        check(not re.search(r"@@FOCUS ", seg), f"the focus moved while typing: {re.findall(r'@@FOCUS .*', seg)}")
        notes.append("no focus change in the Terminal while typing")
        g.screendump(SHOTS / "session-terminal.png")
        # Notes: text, Ctrl+S, a name, Enter.
        open_from_dock(d, "Notes")
        check_clear_of_osk(d, osk, "session with Notes")
        osk.type("Typed with the mouse.")
        since = g.mark()
        osk.chord("ctrl", "s")
        g.wait_for(r"@@DIALOG kind=save dir=(\S+)", timeout=20, since=since)
        g.screendump(SHOTS / "notes-save-dialog.png")
        osk.type("osk-note.txt\n")
        m = g.wait_for(r"@@NOTES_SAVE path=(\S+) result=0 len=(\d+) crc=([0-9a-f]+)", timeout=30, since=since)
        notes.append(f"Notes saved {m.group(1)} ({m.group(2)} B) through the save dialog")
        note_path = m.group(1)
        no_lockdep(g)
        check(not re.search(r"@@OSK_KEYBOARD_SEEN", g.serial()), "a keyboard was seen")
        # Shut Down from the Aurora menu: About, Settings, Welcome, Dark | Sleep, Log Out, Restart, Shut Down
        d.menu_item(7, 1)
        wait_exit(g)
    files, _, _ = pfs_snapshot(data, first_lba=0)

    def content(path):
        for k in (path, path.lstrip("/"), "/" + path.lstrip("/")):
            if k in files:
                return files[k][5]
        return None
    osk_txt = content("alice/osk.txt") or content("home/alice/osk.txt")
    check(osk_txt == b"osk-typed-OK\n", f"osk.txt on the disk: {osk_txt!r} (have {sorted(files)[:40]})")
    rel = note_path[len("/home/"):] if note_path.startswith("/home/") else note_path
    note = content(rel)
    check(note == b"Typed with the mouse.", f"{note_path} on the disk: {note!r}")
    notes.append("osk.txt and the note are on the data disk (host PFS reader)")
    # Release builds carry no key logging (TEST_EVENT is compiled out).
    rel_display = env.BUILD / "release" / "user" / "gui" / "display"
    if rel_display.exists():
        blob = rel_display.read_bytes()
        check(b"KEY key=" not in blob and b"OSK_TAP" not in blob, "the release display server can log keys")
        notes.append("release display server has no key-logging strings")
    return "; ".join(notes)


@scenario
def controls():
    data = blank(WORK / "ctl-home.img", 64 * MIB)
    img = hwimage.build(WORK / "boot-login.img", cmdline="login")
    notes = []
    g = no_keyboard_guest(img, "controls", data_disk=data)
    with g:
        login_screen_ready(g, "create")
        d = Desk(g)
        osk = Osk(d)
        create_first_account(d, osk)
        close_welcome(d)
        # Settings > Keyboard > On-screen keyboard: Off.
        open_from_dock(d, "Settings")
        w = d.window("Settings")
        settings_tab(d, "Keyboard", 2)
        time.sleep(0.5)
        g.screendump(SHOTS / "settings-keyboard.png")

        def choose(index):
            w = d.window("Settings")
            since = g.mark()
            d.click(w["x"] + 290 + 90, w["y"] + TITLE_H + 216 + 13)  # the menu button
            time.sleep(0.5)
            # items drop down below the button, 24 px each (tk menu)
            d.click(w["x"] + 290 + 90, w["y"] + TITLE_H + 216 + 26 + 4 + index * 24 + 12)
            g.wait_for(rf"@@SETTINGS_OSK mode={index}", timeout=15, since=since)
            g.wait_for(rf"@@OSK_REQUEST op={index} ", timeout=15, since=since)
            return since
        since = choose(2)
        g.wait_for(r"@@OSK_SHOW visible=0 reason=mode-off", timeout=15, since=since)
        notes.append("Settings > Keyboard > Off hid it")
        d.refresh()
        since = g.mark()
        d.click(*d.osk_button)
        g.wait_for(r"@@OSK_SHOW visible=1 reason=user", timeout=15, since=since)
        notes.append("menu-bar button showed it")
        osk.hide()
        notes.append("Hide hid it")
        since = g.mark()
        # Aurora menu: 8 items and 2 separators before "Show On-Screen Keyboard"
        d.menu_item(8, 2)
        g.wait_for(r"@@OSK_SHOW visible=1 reason=user", timeout=15, since=since)
        notes.append("Aurora menu > Show On-Screen Keyboard showed it")
        since = choose(1)
        g.wait_for(r"@@OSK visible=1 .* mode=on|@@OSK_REQUEST op=1", timeout=15, since=since)
        # Dark appearance (Aurora menu item 4) and its golden image.
        since = g.mark()
        d.menu_item(3, 0)
        g.wait_for(r"@@THEME dark", timeout=15, since=since)
        time.sleep(0.8)
        notes.append(golden(d, osk, "osk-session-dark"))
        g.screendump(SHOTS / "session-dark.png")
        no_lockdep(g)
        d.menu_item(6, 1)  # Restart
        g.wait_for(r"@@REBOOT|AURORA_MILESTONE serial", timeout=60, since=since)
    g = no_keyboard_guest(img, "controls-2", data_disk=data)
    with g:
        login_screen_ready(g, "login")
        s = g.serial()
        check(re.search(r"@@OSK_SHOW visible=1 reason=mode-on", s), "Always was not remembered")
        notes.append("Always remembered across the reboot (/home/.display.conf), shown on the login screen")
        d = Desk(g)
        osk = Osk(d)
        since = g.mark()
        osk.type(PW + "\n")
        g.wait_for(r"@@SESSION user=alice uid=1000 home=/home/alice method=password", timeout=120, since=since)
        notes.append("logged in again by clicking")
        no_lockdep(g)
    return "; ".join(notes)


@scenario
def resolutions():
    data = blank(WORK / "res-home.img", 64 * MIB)
    img = hwimage.build(WORK / "boot-login.img", cmdline="login")
    g = no_keyboard_guest(img, "resolutions", data_disk=data)
    seen = []
    with g:
        login_screen_ready(g, "create")
        d = Desk(g)
        osk = Osk(d)
        create_first_account(d, osk)
        close_welcome(d)
        open_from_dock(d, "Settings")
        w = d.window("Settings")
        settings_tab(d, "Display", 1)
        st = g.wait_for(r"@@SETTINGS_STATE w=\d+ h=\d+ keymap=\S+ delay=\d+ rate=\d+ modes=(\d+)", timeout=15, since=0)
        nmodes = int(st.group(1))
        check(nmodes >= 2, f"only {nmodes} display modes")
        # the first row of the mode list, then Down/Enter on the OSK for each mode
        w = d.window("Settings")
        d.click(w["x"] + 24 + 60, w["y"] + TITLE_H + 108 + 1 + 12)
        modes = []
        for i in range(nmodes):
            since = g.mark()
            if i:
                osk.key("down")
            osk.key("enter")
            m = g.wait_for(r"@@SETTINGS_MODE w=(\d+) h=(\d+)", timeout=20, since=since)
            mw, mh = int(m.group(1)), int(m.group(2))
            g.wait_for(rf"@@SCREEN w={mw} h={mh}", timeout=30, since=since)
            time.sleep(1.2)
            d.refresh()
            vis, panel, keys, _ = osk.layout()
            check(vis, f"{mw}x{mh}: OSK hidden")
            check_clear_of_osk(d, osk, f"{mw}x{mh}")
            check(panel[1] + panel[3] <= d.dock["Terminal"][2], f"{mw}x{mh}: OSK {panel} over the dock")
            small = min(min(k[2], k[3]) for k in keys.values())
            check(small >= 32, f"{mw}x{mh}: a key cell is {small} px")
            check(len(keys) >= 61, f"{mw}x{mh}: {len(keys)} keys")
            modes.append(f"{mw}x{mh} ({panel[2]}x{panel[3]}, smallest key cell {small})")
            if (mw, mh) in ((800, 600), (1920, 1080), (2560, 1440)):
                g.screendump(SHOTS / f"mode-{mw}x{mh}.png")
            seen.append((mw, mh))
        no_lockdep(g)
    return f"{len(seen)} modes: " + ", ".join(modes)


@scenario
def usb_install():
    stick = WORK / "live-stick.img"
    hwimage.build(stick, cmdline="login")
    nvme = blank(WORK / "inst-nvme.img", 1024 * MIB)
    notes = []
    extra = ["-drive", f"file={nvme},format=raw,if=none,id=nv", "-device", "nvme,drive=nv,serial=AURORAVM01",
             "-drive", f"file={stick},format=raw,if=none,id=stick,snapshot=on",
             "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0"]
    g = no_keyboard_guest(stick, "usb-live", extra=extra, boot_disk=False)
    with g:
        login_screen_ready(g, "create")
        d = Desk(g)
        osk = Osk(d)
        create_first_account(d, osk)
        close_welcome(d)
        open_from_dock(d, "Terminal")
        m = terminal(osk, "install --list", r"@@TERM (nvme0) (\d+) ")
        g.wait_for(r"@@TERM usb0 ", timeout=10, since=0)
        notes.append(f"live stick, first account, Terminal: install --list shows nvme0 ({m.group(2)} sectors) and usb0")
        since = g.mark()
        osk.type("sudo install --yes nvme0\n")
        g.wait_for(r"@@PASSWORD_PROMPT pid=\d+ tty=1", timeout=60, since=since)
        osk.type(PW + "\n")
        g.wait_for(rf"@@TERM install: done; nvme0 now boots Aurora {re.escape(VERSION)} \(files verified",
                   timeout=900, since=since)
        notes.append("sudo install --yes nvme0 typed on the OSK: done, files verified")
        no_lockdep(g)
        d.menu_item(7, 1)  # Shut Down
        wait_exit(g)
    extra = ["-drive", f"file={nvme},format=raw,if=none,id=nv", "-device", "nvme,drive=nv,serial=AURORAVM01,bootindex=0"]
    g = no_keyboard_guest(stick, "usb-installed", extra=extra, boot_disk=False)
    with g:
        h = g.wait_for(r"@@HOME dev=(\S+) formatted=(\d)", timeout=300, since=0)
        check(h.group(1) == "nvme0p2", f"installed system: {h.group(0)}")
        # The installer copies the running (test) kernel; its boot menu has no
        # `login`, so this test build logs in as root by itself, and the OSK
        # stays hidden in that autologin (D-OSK-5). Show it from the menu
        # bar and use it there.
        g.wait_for(r"@@SESSION user=root uid=0 home=/home method=autologin", timeout=300, since=0)
        g.wait_for(r"@@OSK_SHOW visible=0 reason=autologin", timeout=60, since=0)
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Welcome", timeout=120, since=0)
        time.sleep(1.0)
        d = Desk(g)
        osk = Osk(d)
        since = g.mark()
        d.click(*d.osk_button)
        g.wait_for(r"@@OSK_SHOW visible=1 reason=user", timeout=15, since=since)
        close_welcome(d)
        open_from_dock(d, "Terminal")
        terminal(osk, "echo installed-OK > /home/inst.txt")
        terminal(osk, "cat /home/inst.txt", r"@@TERM installed-OK\s*$")
        g.screendump(SHOTS / "installed-terminal.png")
        notes.append("the NVMe disk boots (home on nvme0p2); the OSK from the menu-bar button types in its Terminal")
        no_lockdep(g)
    return "; ".join(notes)


# ---- the kernel's passphrase keypad (D-OSK-6) ------------------------------------------------

class Keypad:
    """The boot passphrase prompt's keypad (kernel, framebuffer)."""

    def __init__(self, g):
        self.g = g
        text = g.serial()
        m = list(re.finditer(r"@@BOOTPAD_SHOW w=(\d+) h=(\d+)", text))[-1]
        self.screen = (int(m.group(1)), int(m.group(2)))
        self.keys = {}
        for k in re.finditer(r"@@BOOTPAD_KEY id=(\S+) x=(\d+) y=(\d+)", text[m.start():]):
            self.keys.setdefault(k.group(1), (int(k.group(2)), int(k.group(3))))
        c = re.findall(r"@@BOOTPAD_CURSOR x=(\d+) y=(\d+)", text[m.start():])
        self.cursor = (int(c[-1][0]), int(c[-1][1])) if c else (self.screen[0] // 2, self.screen[1] // 2)

    def click(self, key):
        x, y = self.keys[key]
        dx, dy = x - self.cursor[0], y - self.cursor[1]
        since = self.g.mark()
        if dx or dy:
            self.g.mouse_move(dx, dy)
            self.g.wait_for(rf"@@BOOTPAD_CURSOR x={x} y={y}\b", timeout=20, since=since)
            self.cursor = (x, y)
        since = self.g.mark()
        self.g.mouse_button(True)
        self.g.mouse_button(False)
        self.g.wait_for(r"@@KEY key=\* src=crypt-keypad", timeout=20, since=since)

    def type(self, text):
        for ch in text:
            if ch == "\n":
                self.click("enter")
                continue
            if ch.isupper():
                self.click("shift")
                self.click(ch.lower())
            else:
                self.click("space" if ch == " " else ch)


def wait_pad(g, n, timeout):
    """Until the keypad has been shown n times (once per prompt)."""
    deadline = time.time() + timeout
    while g.serial().count("@@BOOTPAD_SHOW") < n:
        check(g.alive(), "QEMU exited before the passphrase prompt")
        check(time.time() < deadline, f"passphrase prompt {n} did not come:\n{g.serial()[-2000:]}")
        time.sleep(0.2)
    time.sleep(0.3)


@scenario
def boot_passphrase():
    data = blank(WORK / "crypt-home.img", 64 * MIB)
    img = hwimage.build(WORK / "boot-crypt-new.img", cmdline="login crypt=new")
    notes = []
    phrase = "Aurora-Key-5"
    g = no_keyboard_guest(img, "crypt-new", data_disk=data)
    with g:
        wait_pad(g, 1, 300)
        time.sleep(0.5)
        g.screendump(SHOTS / "boot-keypad.png")
        Keypad(g).type(phrase + "\n")
        wait_pad(g, 2, 60)  # "Repeat the passphrase"
        Keypad(g).type(phrase + "\n")
        g.wait_for(r"@@CRYPT_FORMAT ok=1", timeout=300, since=0)
        g.wait_for(r"@@HOME dev=\S+ formatted=1 crypt=1", timeout=120, since=0)
        notes.append("crypt=new: passphrase and repeat clicked on the kernel keypad; volume formatted")
        login_screen_ready(g, "create")
        d = Desk(g)
        osk = Osk(d)
        create_first_account(d, osk)
        notes.append("then the first account on the OSK")
        no_lockdep(g)
        d.menu_item(7, 1)
        wait_exit(g)
    img2 = hwimage.build(WORK / "boot-crypt.img", cmdline="login")
    g = no_keyboard_guest(img2, "crypt-unlock", data_disk=data)
    with g:
        wait_pad(g, 1, 300)
        Keypad(g).type("wrong\n")
        g.wait_for(r"@@CRYPT_UNLOCK ok=0 attempt=1 reason=pass", timeout=300, since=0)
        wait_pad(g, 2, 120)
        Keypad(g).type(phrase + "\n")
        g.wait_for(r"@@CRYPT_UNLOCK ok=1 attempt=2", timeout=300, since=0)
        login_screen_ready(g, "login")
        d = Desk(g)
        osk = Osk(d)
        since = g.mark()
        osk.type(PW + "\n")
        g.wait_for(r"@@SESSION user=alice uid=1000 home=/home/alice method=password", timeout=120, since=since)
        notes.append("after a reboot: a wrong passphrase refused, the right one unlocked /home, alice logged in")
        no_lockdep(g)
    return "; ".join(notes)


@scenario
def release_image():
    """The release image (no markers, no root autologin): screenshots only.
    The OSK must look like the test build's golden image on its
    first-account screen; the account is created by clicking keys at
    the positions osk_geometry() gives, and the session shows the OSK
    above the dock."""
    img = env.BUILD / "release" / "aurora.img"
    check(img.exists(), "build/release/aurora.img missing (make osk builds it)")
    data = blank(WORK / "rel-home.img", 64 * MIB)
    g = no_keyboard_guest(img, "release", data_disk=data)
    notes = []
    with g:
        m = g.wait_for(r"AURORA_DESKTOP_READY (\d+)x(\d+)", timeout=300, since=0)
        sw, sh = int(m.group(1)), int(m.group(2))
        time.sleep(8.0)  # the login app starts (no marker in a release build)
        panel, keys = osk_geometry(sw, sh, False)
        cursor = [sw // 2, sh // 2]

        def compare(name, panel, masks=()):
            img_ = shot(g, name).crop(*panel)
            want = imgdiff.read_png(GOLDEN / "osk-login-light.png")
            bad, total, worst = imgdiff.diff(img_, want, 8, masks)
            imgdiff.write_png(SHOTS / f"{name}-region.png", img_)
            check(bad <= max(64, total * 0.001), f"{name}: {bad} of {total} pixels differ from osk-login-light.png")
            return f"{bad}/{total} px"
        notes.append("release first-account screen: OSK matches the golden image (" + compare("release-login", panel) + ")")

        def click(sc):
            x, y = keys[sc][0], keys[sc][1]
            g.mouse_move(x - cursor[0], y - cursor[1])
            cursor[0], cursor[1] = x, y
            time.sleep(0.15)
            g.mouse_button(True)
            g.mouse_button(False)
            time.sleep(0.35)

        def type_(text):
            for ch in text:
                sc, shift = US[ch]
                if shift:
                    click(0x2A)
                click(sc)
        type_("alice\n")
        type_(PW + "\n")
        type_(PW + "\n")
        time.sleep(25.0)  # Argon2id, the session, Welcome
        g.screendump(SHOTS / "release-session.png")
        spanel, _ = osk_geometry(sw, sh, True)
        corners = [(0, 0, 16, 16), (spanel[2] - 16, 0, 16, 16), (0, spanel[3] - 16, 16, 16),
                   (spanel[2] - 16, spanel[3] - 16, 16, 16)]  # rounded corners show the wallpaper
        notes.append("first account created by clicking; the session shows the OSK above the dock (" +
                     compare("release-session-osk", spanel, corners) + ")")
        check("AURORA_PANIC" not in g.serial(), "kernel panic")
    return "; ".join(notes)


ALL = [("first-account", first_account), ("controls", controls), ("resolutions", resolutions),
       ("usb-install", usb_install), ("boot-passphrase", boot_passphrase), ("release-image", release_image)]


def main():
    global UPDATE
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--update-goldens", action="store_true")
    args = ap.parse_args()
    UPDATE = args.update_goldens
    SHOTS.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for name, fn in ALL:
        if args.only and name not in args.only:
            continue
        fn()
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"osk-smp{SMP}.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if not r["ok"]]
    print(f"\nosk: {len(results) - len(failed)}/{len(results)} passed (-smp {SMP})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
