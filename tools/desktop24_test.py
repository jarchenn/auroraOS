#!/usr/bin/env python3
"""2.4 acceptance tests (desktop and apps), on the `test` build in QEMU.

One desktop guest (-vga std, 512 MiB) runs the scenarios in order:
  wm-desktops       four virtual desktops: Ctrl+Alt+1..4 switch, Ctrl+Alt+Shift+N moves the focused
                    window; windows of other desktops are not drawn (screen pixels) and get no focus
  wm-snap-tile      Ctrl+Alt+Left/Right snap to the work area's halves, Ctrl+Alt+Down gives the size
                    back, a title drag to the screen edge snaps, Ctrl+Alt+T tiles three windows
                    without overlap
  notifications     `notify` posts; the banner, then the centre (Ctrl+Alt+N) match a golden image;
                    Down/Delete/Escape from the keyboard

Usage: desktop24_test.py [--only NAME ...] [--update-goldens] [--smp N]
Results: build/test-results/desktop24.json, screenshots in build/test-results/desktop24/.
"""
import argparse
import json
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import imgdiff  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from interaction_test import Desktop, TITLE_H  # noqa: E402

OUT = env.RESULTS
SHOTS = OUT / "desktop24"
IMG = env.BUILD / "test" / "aurora.img"
GOLDEN = env.ROOT / "tests" / "golden"
TOL, MAX_DIFF, MIN_SLACK = 8, 0.001, 64  # as tools/desktop_test.py
UPDATE = False
MENUBAR_H = 26


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


def shot(d, name):
    path = SHOTS / f"{name}.ppm"
    d.g.screendump_ppm(path)
    img = imgdiff.read_ppm(path)
    imgdiff.write_png(SHOTS / f"{name}.png", img)
    path.unlink()
    return img


def park(d):
    d.move_to(2, d.screen[1] - 2)


def golden(d, name, region, settle=0.8, mask=()):
    park(d)
    time.sleep(settle)
    return golden_img(shot(d, name).crop(*region), name, mask)


def golden_img(img, name, mask=()):
    gpath = GOLDEN / f"{name}.png"
    imgdiff.write_png(SHOTS / f"{name}-region.png", img)
    if UPDATE:
        imgdiff.write_png(gpath, img)
        return f"{name}: golden written ({img.w}x{img.h}); inspect it before committing"
    check(gpath.exists(), f"golden image {gpath.name} missing (run with --update-goldens and inspect it)")
    want = imgdiff.read_png(gpath)
    check((want.w, want.h) == (img.w, img.h), f"{name}: size {img.w}x{img.h}, golden {want.w}x{want.h}")
    bad, total, worst = imgdiff.diff(img, want, TOL, mask)
    check(bad <= max(MIN_SLACK, total * MAX_DIFF),
          f"{name}: {bad} of {total} pixels differ from the golden image (largest delta {worst})")
    return f"{name} {bad}/{total} px differ" + (f" ({len(mask)} masked area(s))" if mask else "")


def win_golden(d, name, wname):
    """The whole window (frame and title bar) of the newest window named wname."""
    w = window(d, wname)
    return golden(d, name, (w["x"], w["y"], w["w"], w["h"]))


def windows(d):
    """Open windows by id from the 2.4 WIN markers (with name/desk/snap)."""
    wins = {}
    s = d.g.serial()
    for m in re.finditer(r"@@WIN id=(\d+) app=(\w+) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) state=(\w+) name=(\S+) "
                         r"desk=(\d+) snap=(\d+)", s):
        wins[int(m.group(1))] = dict(id=int(m.group(1)), app=m.group(2), x=int(m.group(3)), y=int(m.group(4)),
                                     w=int(m.group(5)), h=int(m.group(6)), state=m.group(7), name=m.group(8),
                                     desk=int(m.group(9)), snap=int(m.group(10)))
    for m in re.finditer(r"@@WIN_CLOSE id=(\d+)", s):
        wins.pop(int(m.group(1)), None)
    return wins


def window(d, name):
    ws = [w for w in windows(d).values() if w["name"] == name]
    check(ws, f"no open window named {name}")
    return ws[-1]


def focused(d):
    f = re.findall(r"@@FOCUS id=(\d+) app=\w+ name=(\S+) desk=(\d+)", d.g.serial())
    return (f[-1][1], int(f[-1][2])) if f else (None, 0)


def wait_focus(d, name, since, timeout=20):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if focused(d)[0] == name:
            time.sleep(0.2)
            return
        if not d.g.alive() or "AURORA_PANIC" in d.g.serial():
            raise GuestError("guest died")
        time.sleep(0.05)
    raise GuestError(f"focus is {focused(d)}, expected {name}")


def keys(d, *ks, n=1, pause=0.12):
    for _ in range(n):
        d.g.key(*ks)
        time.sleep(pause)


def ctrl(d, k, name=None):
    since = d.g.mark()
    d.g.key("ctrl", k)
    if name:
        wait_focus(d, name, since)
    return since


def term(d, line, expect=None, timeout=30):
    ctrl(d, "1", "Terminal")
    return d.terminal(line, expect, timeout)


def close_focused(d):
    since = d.g.mark()
    d.g.key("ctrl", "w")
    m = d.g.wait_for(r"@@(NOTES_DIALOG unsaved|WIN_CLOSE id=\d+)", timeout=15, since=since)
    if "unsaved" in m.group(0):
        d.g.key("d")
        d.g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=10, since=since)


def close_all(d):
    for _ in range(30):
        ws = windows(d)
        if not ws:
            break
        if not [w for w in ws.values() if w["desk"] == focused(d)[1]]:
            other = sorted(ws.values(), key=lambda w: w["id"])[0]["desk"]  # the rest is on another desktop
            since = d.g.mark()
            d.g.key("ctrl", "alt", str(other))
            d.g.wait_for(rf"@@DESK cur={other}", timeout=10, since=since)
            time.sleep(0.3)
        close_focused(d)
        time.sleep(0.2)
    check(not windows(d), "could not close every window")
    if focused(d)[1] != 1:
        since = d.g.mark()
        d.g.key("ctrl", "alt", "1")
        d.g.wait_for(r"@@DESK cur=1", timeout=10, since=since)


def launch_menu(d, label, name):
    """Opens an app from the Apps menu with the keyboard only (F10, Left, arrows, Enter)."""
    since = d.g.mark()
    d.g.key("f10")
    d.g.wait_for(r"@@MENU open=aurora", timeout=10, since=since)
    d.g.key("left")
    d.g.wait_for(r"@@MENU open=apps", timeout=10, since=since)
    for _ in range(20):
        s2 = d.g.mark()
        d.g.key("down")
        m = d.g.wait_for(r"@@MENU_HOVER item=(.*)", timeout=10, since=s2)
        if m.group(1).strip() == label:
            break
    else:
        raise GuestError(f"no {label} in the Apps menu")
    d.g.key("ret")
    wait_focus(d, name, since, timeout=60)


# ---------------------------------------------------------------------------
# window management

def pixel_is_title(img, x, y):
    return img.pixel(x, y) == (0xEC, 0xEC, 0xF0)  # light theme title_active


def s_wm_desktops(d):
    ctrl(d, "1", "Terminal")
    t = window(d, "Terminal")
    check(t["desk"] == 1, f"Terminal on desktop {t['desk']}")
    since = d.g.mark()
    d.g.key("ctrl", "alt", "2")
    d.g.wait_for(r"@@DESK cur=2", timeout=10, since=since)
    d.g.wait_for(r"@@FOCUS id=0 app=none name=none desk=2", timeout=10, since=since)
    park(d)
    time.sleep(0.6)
    img = shot(d, "desk2-empty")
    tx, ty = t["x"] + t["w"] // 2 + 120, t["y"] + 6
    check(not pixel_is_title(img, tx, ty), "desktop 2 still shows the Terminal's title bar")
    ctrl(d, "3", "Notes")
    check(window(d, "Notes")["desk"] == 2, "Notes did not open on desktop 2")
    # Alt+Tab stays on this desktop
    since = d.g.mark()
    d.g.key("alt", "tab")
    time.sleep(0.5)
    check(focused(d) == ("Notes", 2), f"Alt+Tab left desktop 2: {focused(d)}")
    since = d.g.mark()
    d.g.key("ctrl", "alt", "1")
    d.g.wait_for(r"@@DESK cur=1", timeout=10, since=since)
    wait_focus(d, "Terminal", since)
    img = shot(d, "desk1")
    check(pixel_is_title(img, tx, ty), "desktop 1 does not show the Terminal")
    # move the Terminal to desktop 3: desktop 1 is empty, desktop 3 has it
    since = d.g.mark()
    d.g.key("ctrl", "alt", "shift", "3")
    d.g.wait_for(r"@@WIN id=\d+ app=Terminal .* desk=3", timeout=10, since=since)
    d.g.wait_for(r"@@FOCUS id=0 app=none name=none desk=1", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ctrl", "alt", "3")
    d.g.wait_for(r"@@DESK cur=3", timeout=10, since=since)
    wait_focus(d, "Terminal", since)
    # the dock (or Ctrl+3) brings Notes back: its desktop is shown
    since = d.g.mark()
    d.g.key("ctrl", "3")
    d.g.wait_for(r"@@DESK cur=2", timeout=10, since=since)
    wait_focus(d, "Notes", since)
    # clicking the menu-bar square for desktop 3
    m = re.findall(r"@@MENUBAR_24 bell_x=(\d+) desk_x=(\d+) desk_step=(\d+) apps_x=(\d+) y=(\d+)", d.g.serial())[-1]
    dx, step, my = int(m[1]), int(m[2]), int(m[4])
    since = d.g.mark()
    d.click(dx + 2 * step, my)
    d.g.wait_for(r"@@DESK cur=3", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ctrl", "alt", "1")
    d.g.wait_for(r"@@DESK cur=1", timeout=10, since=since)
    close_all(d)
    return ("Ctrl+Alt+2 showed an empty desktop (no Terminal title bar on screen); Notes opened on 2; Alt+Tab "
            "stayed on 2; Ctrl+Alt+Shift+3 moved the Terminal; Ctrl+3 switched to Notes' desktop; the menu-bar "
            "square switched to 3")


def work_area(d):
    m = re.findall(r"@@DOCK_ITEM app=\w+ x=\d+ y=(\d+)", d.g.serial())
    dock_y = int(m[-1]) - 10  # DOCK_PAD
    return (0, MENUBAR_H, d.screen[0], dock_y - 6 - MENUBAR_H)


def s_wm_snap_tile(d):
    ctrl(d, "3", "Notes")
    before = window(d, "Notes")
    wx, wy, ww, wh = work_area(d)
    half = (ww - 12) // 2
    since = d.g.mark()
    d.g.key("ctrl", "alt", "left")
    d.g.wait_for(r"@@SNAP id=\d+ how=left", timeout=10, since=since)
    d.g.wait_for(r"@@WIN_ACK id=\d+ app=Notes serial=\d+ w=\d+ h=\d+ match=1", timeout=15, since=since)
    n = window(d, "Notes")
    check((n["x"], n["y"], n["w"], n["h"], n["snap"]) == (wx + 4, wy + 4, half, wh - 4, 1),
          f"left half: {n}, want {(wx + 4, wy + 4, half, wh - 4)}")
    since = d.g.mark()
    d.g.key("ctrl", "alt", "right")
    d.g.wait_for(r"@@SNAP id=\d+ how=right", timeout=10, since=since)
    n = window(d, "Notes")
    check((n["x"], n["w"], n["snap"]) == (wx + 8 + half, half, 2), f"right half: {n}")
    since = d.g.mark()
    d.g.key("ctrl", "alt", "down")
    d.g.wait_for(r"@@WIN id=\d+ app=Notes .* snap=0", timeout=10, since=since)
    n = window(d, "Notes")
    check((n["x"], n["y"], n["w"], n["h"]) == (before["x"], before["y"], before["w"], before["h"]),
          f"restore gave {n}, want {before}")
    # mouse: drag the title bar to the left screen edge
    sx, sy = n["x"] + n["w"] // 2, n["y"] + TITLE_H // 2
    since = d.g.mark()
    d.drag(sx, sy, 0, sy)
    d.g.wait_for(r"@@SNAP_PREVIEW how=1", timeout=10, since=since)
    d.g.wait_for(r"@@SNAP id=\d+ how=left", timeout=10, since=since)
    n = window(d, "Notes")
    check((n["x"], n["w"], n["snap"]) == (wx + 4, half, 1), f"drag snap: {n}")
    # tile three windows
    ctrl(d, "1", "Terminal")
    ctrl(d, "2", "Files")
    since = d.g.mark()
    d.g.key("ctrl", "alt", "t")
    m = d.g.wait_for(r"@@TILE n=(\d+) cols=(\d+) rows=(\d+)", timeout=10, since=since)
    check(m.group(1) == "3", f"tiled {m.group(1)} windows")
    time.sleep(1.5)
    ws = [w for w in windows(d).values() if w["desk"] == 1]
    rects = [(w["x"], w["y"], w["w"], w["h"]) for w in ws]
    for i, a in enumerate(rects):
        check(a[0] >= wx and a[1] >= wy and a[0] + a[2] <= wx + ww and a[1] + a[3] <= wy + wh,
              f"tiled window {a} outside the work area {(wx, wy, ww, wh)}")
        for b in rects[i + 1:]:
            overlap = a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3]
            check(not overlap, f"tiled windows overlap: {a} {b}")
    shot(d, "tiled")
    close_all(d)
    return (f"left half {half}x{wh - 4} at ({wx + 4},{wy + 4}), right half, restore to {before['w']}x{before['h']}; "
            f"title drag to x=0 previewed and snapped; Ctrl+Alt+T tiled 3 windows {m.group(2)}x{m.group(3)} "
            f"without overlap: {rects}")


def notify_geom(d):
    # user/gui/server/notify.c banner_rect, without the rounded corners (what is behind shows there)
    return (d.screen[0] - 330 - 8 + 12, MENUBAR_H + 8 + 4, 330 - 24, 66 - 8)


def s_notifications(d):
    ctrl(d, "1", "Terminal")
    park(d)
    term(d, 'notify "Backup finished" "12 files copied to the stick"')
    d.g.wait_for(r'@@NOTIFY n=1 app=notify title="Backup finished" body="12 files copied to the stick"', timeout=20)
    time.sleep(0.4)
    img = shot(d, "notify-banner-full").crop(*notify_geom(d))
    r = [golden_img(img, "notify-banner")]
    term(d, 'notify "Second" "another one"')
    d.g.wait_for(r'@@NOTIFY n=2 ', timeout=20)
    since = d.g.mark()
    d.g.key("ctrl", "alt", "n")
    d.g.wait_for(r"@@NOTIFY_CENTER open=1 n=2", timeout=10, since=since)
    wx, wy, ww, wh = work_area(d)
    panel = (d.screen[0] - 330 - 8, wy + 6, 330, wh - 12)
    r.append(golden(d, "notify-center", panel))
    since = d.g.mark()
    d.g.key("down")
    d.g.wait_for(r'@@NOTIFY_SELECT index=1 title="Backup finished"', timeout=10, since=since)
    d.g.key("delete")
    d.g.wait_for(r"@@NOTIFY_DISMISS n=1", timeout=10, since=since)
    d.g.key("esc")
    d.g.wait_for(r"@@NOTIFY_CENTER open=0 n=1", timeout=10, since=since)
    # the bell opens it too
    m = re.findall(r"@@MENUBAR_24 bell_x=(\d+) desk_x=\d+ desk_step=\d+ apps_x=\d+ y=(\d+)", d.g.serial())[-1]
    since = d.g.mark()
    d.click(int(m[0]), int(m[1]))
    d.g.wait_for(r"@@NOTIFY_CENTER open=1 n=1", timeout=10, since=since)
    d.g.key("shift", "delete")
    d.g.wait_for(r"@@NOTIFY_DISMISS n=0", timeout=10, since=since)
    d.g.key("esc")
    d.g.wait_for(r"@@NOTIFY_CENTER open=0 n=0", timeout=10, since=since)
    close_all(d)
    return "; ".join(r) + "; Down, Delete, Shift+Delete and Escape worked; the menu-bar bell opened the centre"


# ---------------------------------------------------------------------------
# search

TCG_SLOWDOWN = 3.9  # QEMU TCG on the test host, measured (STATUS.md 2.4)


def s_search_index(d):
    m = term(d, "indexd stats", r"@@TERM entries=(\d+) scans=(\d+) events=(\d+) rescans=(\d+)")
    entries = int(m.group(1))
    check(entries > 100, f"only {entries} entries indexed")
    # acceptance: a new file is found within 2 s of its creation (guest time)
    probes = []
    for i in range(3):
        name = f"/home/probe{i}-a24.txt"  # fixed: the Search golden shows it (fresh disk per run)
        since = d.g.mark()
        d.g.type_text(f"indexd probe {name}\n")
        t0 = time.time()
        m = d.g.wait_for(r"@@TERM indexd: probe found (\S+) after (\d+) ms guest time \((\d+) queries\)", timeout=60,
                         since=since)
        host_ms = int((time.time() - t0) * 1000)
        check(m.group(1) == name, f"probe found {m.group(1)}")
        probes.append((int(m.group(2)), host_ms, int(m.group(3))))
    worst = max(p[0] for p in probes)
    check(worst < 2000, f"a new file took {worst} ms of guest time to be found")
    # rename and remove follow too
    d.terminal(f"mv {name} /home/renamed-probe.txt")
    m = term(d, "indexd query renamed-probe", r"@@TERM (/home/renamed-probe\.txt)")
    d.terminal("rm /home/renamed-probe.txt")
    since = d.g.mark()
    d.terminal("indexd query renamed-probe")
    d.terminal("echo query-done", r"@@TERM query-done")
    check("@@TERM /home/renamed-probe.txt" not in d.g.serial()[since:], "a removed file is still found")
    # the Search window, keyboard only
    since = d.g.mark()
    d.g.key("ctrl", "alt", "spc")
    wait_focus(d, "Search", since, timeout=60)
    d.g.type_text("probe1-")
    m = d.g.wait_for(r'@@SEARCH query="probe1-" hits=(\d+) first=(\S+)', timeout=20, since=since)
    check(m.group(1) == "1" and m.group(2).startswith("/home/probe1-"), f"search window: {m.group(0)}")
    r = win_golden_masked(d, "search-results", "Search")
    since = d.g.mark()
    d.g.key("down")
    d.g.key("ret")
    m = d.g.wait_for(r"@@SEARCH_OPEN path=(\S+) app=(\w+)", timeout=20, since=since)
    check(m.group(2) == "notes", f"opened with {m.group(2)}")
    wait_focus(d, "Notes", since)
    d.g.wait_for(r"@@NOTES_LOAD path=/home/probe1-\S+ result=0", timeout=20, since=since)
    close_all(d)
    gs = ", ".join(f"{g} ms" for g, _, _ in probes)
    return (f"{entries} entries indexed at login; 3 new files found after {gs} of guest time (CLOCK_MONOTONIC_RAW, HPET; "
            f"TCG runs ~{TCG_SLOWDOWN}x slower than real time, so the guest "
            f"figure is the real-time estimate); rename and remove followed; Search window found and opened the "
            f"file with the keyboard; {r}")


def win_golden_masked(d, name, wname):
    """The window's content below the title bar (the title and shadow depend on focus)."""
    w = window(d, wname)
    return golden(d, name, (w["x"], w["y"] + TITLE_H, w["w"], w["h"] - TITLE_H))


# ---------------------------------------------------------------------------
# Files

def preview_golden(d, name):
    """Only the preview panel (files.c preview_rect): the list behind it depends on earlier scenarios."""
    w = window(d, "Files")
    cx, cy, cw, ch = w["x"], w["y"] + TITLE_H, w["w"], w["h"] - TITLE_H
    # masked: the info line (size and modification date: files.c paint_preview, y 32..52)
    return golden(d, name, (cx + 150 + 24, cy + 44 + 16, cw - 150 - 48, ch - 44 - 26 - 28), mask=[(0, 30, 442, 24)])


def files_goto(d, place_index, path):
    ctrl(d, "2", "Files")
    since = d.g.mark()
    d.g.key("tab")
    d.g.wait_for(r"@@FILES_FOCUS locations", timeout=10, since=since)
    keys(d, "up", n=6)  # back to Home (wraps: 5 places)
    keys(d, "down", n=place_index)
    s2 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(rf"@@FILES path={re.escape(path)} entries=\d+", timeout=10, since=s2)
    return s2


def files_select(d, since, name):
    ents = re.findall(r"@@FILES_ENTRY i=(\d+) name=(\S+)", d.g.serial()[since:])
    idx = [int(i) for i, n in ents if n == name]
    check(idx, f"{name} not listed: {ents}")
    s = d.g.mark()
    keys(d, "down", n=idx[-1] + 1, pause=0.08)
    d.g.wait_for(rf"@@FILES_SELECT name={re.escape(name)} clicks=0", timeout=10, since=s)


def s_files_preview(d):
    term(d, "echo hello preview > /home/pv.txt")
    # Home (place 0): fold the place list back first (Tab to Locations, up to the top)
    ctrl(d, "2", "Files")
    since = d.g.mark()
    d.g.key("tab")
    d.g.wait_for(r"@@FILES_FOCUS locations", timeout=10, since=since)
    keys(d, "down", n=2)
    s2 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@FILES path=/system entries=\d+", timeout=10, since=s2)
    for folder in ("share", "images"):
        files_select(d, s2, folder)
        s3 = d.g.mark()
        d.g.key("ret")
        d.g.wait_for(rf"@@FILES path=\S*/{folder} entries=\d+", timeout=10, since=s3)
        s2 = s3
    files_select(d, s2, "aurora-alpha.png")
    since = d.g.mark()
    d.g.key("spc")
    m = d.g.wait_for(r"@@FILES_PREVIEW path=(\S+) kind=image result=(\d+) w=(\d+) h=(\d+)", timeout=20, since=since)
    check(m.group(2) == "0", f"image preview failed: {m.group(0)}")
    w = window(d, "Files")
    r = [golden(d, "files-preview-image", (w["x"], w["y"] + TITLE_H, w["w"], w["h"] - TITLE_H),
                mask=[(150 + 24, 44 + 16 + 30, 442, 24)])]  # the preview's info line (a date)
    since = d.g.mark()
    d.g.key("esc")
    d.g.wait_for(r"@@FILES_PREVIEW_OPEN 0", timeout=10, since=since)
    # a text file in /home
    since = d.g.mark()
    d.g.key("tab")
    keys(d, "up", n=2)  # System (2) -> Home (0)
    s2 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@FILES path=/home entries=\d+", timeout=10, since=s2)
    files_select(d, s2, "pv.txt")
    since = d.g.mark()
    d.g.key("spc")
    m = d.g.wait_for(r"@@FILES_PREVIEW path=/home/pv.txt kind=text bytes=(\d+) binary=0", timeout=20, since=since)
    check(m.group(1) == str(len("hello preview\n")), f"text preview read {m.group(1)} bytes")
    r.append(preview_golden(d, "files-preview-text"))
    d.g.key("spc")
    close_all(d)
    return "; ".join(r) + f"; image {m.group(0) and 'aurora-alpha.png'} and pv.txt previewed with Space, closed with Escape"


def s_files_snapshots(d):
    term(d, "echo before snapshot > /home/snapfile.txt")
    d.terminal("snapshot create before24", r"@@TERM snapshot before24: create done")
    d.terminal("echo after the snapshot, longer > /home/snapfile.txt")
    s2 = None
    ctrl(d, "2", "Files")
    since = d.g.mark()
    d.g.key("tab")
    d.g.wait_for(r"@@FILES_FOCUS locations", timeout=10, since=since)
    keys(d, "down", n=4)
    s2 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@FILES path=/snapshots entries=(\d+) err=0", timeout=10, since=s2)
    files_select(d, s2, "before24")
    since = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@FILES_SNAPSHOT name=before24 mounted=1", timeout=20, since=since)
    d.g.wait_for(r"@@FILES path=/snapshots/before24 entries=\d+", timeout=20, since=since)
    files_select(d, since, "snapfile.txt")
    s3 = d.g.mark()
    d.g.key("spc")
    m = d.g.wait_for(r"@@FILES_PREVIEW path=/snapshots/before24/snapfile.txt kind=text bytes=(\d+)", timeout=20, since=s3)
    check(m.group(1) == str(len("before snapshot\n")), f"the snapshot's file has {m.group(1)} bytes")
    r = preview_golden(d, "files-snapshot")
    d.g.key("esc")
    close_all(d)
    term(d, "snapshot unmount before24")
    term(d, "snapshot delete before24")
    close_all(d)
    return (f"Locations > Snapshots listed the snapshot; Enter mounted it read-only and opened it; the preview shows "
            f"the old content ({m.group(1)} bytes, the file now holds the newer text); {r}")


# ---------------------------------------------------------------------------
# apps: each opened from the Apps menu and used with the keyboard only

def s_app_calculator(d):
    launch_menu(d, "Calculator", "Calculator")
    since = d.g.mark()
    d.g.type_text("12*(3+4)-5/2\n")
    m = d.g.wait_for(r'@@CALC expr="12\*\(3\+4\)-5/2" err=0 result="([^"]*)"', timeout=20, since=since)
    check(m.group(1) == "81.5", f"12*(3+4)-5/2 = {m.group(1)}")
    r = [win_golden_masked(d, "app-calculator", "Calculator")]
    since = d.g.mark()
    d.g.key("ctrl", "c")
    d.g.wait_for(r'@@CLIP_SET len=4 crc=\w+ from=Calculator', timeout=10, since=since)
    # the buttons from the keyboard: Escape (C), arrows to 7, Space
    since = d.g.mark()
    d.g.key("esc")
    d.g.wait_for(r"@@CALC clear", timeout=10, since=since)
    d.g.key("down")
    d.g.wait_for(r"@@CALC focus=7", timeout=10, since=since)
    d.g.key("spc")
    d.g.type_text("^2=")
    d.g.wait_for(r'@@CALC expr="7\^2" err=0 result="49"', timeout=10, since=since)
    d.g.type_text("+1\n")  # an operator continues from the result
    d.g.wait_for(r'@@CALC expr="49\+1" err=0 result="50"', timeout=10, since=since)
    d.g.key("esc")
    d.g.type_text("1/0\n")
    d.g.wait_for(r'@@CALC expr="1/0" err=3 result="Division by zero"', timeout=10, since=since)
    d.g.type_text("2^0.5*2^0.5\n")
    m = d.g.wait_for(r'@@CALC expr="2\^0.5\*2\^0.5" err=0 result="([^"]*)"', timeout=10, since=since)
    close_all(d)
    return "; ".join(r) + f"; 12*(3+4)-5/2 = 81.5 (copied), button 7 by arrows+Space, 7^2 = 49, +1 = 50, 1/0 refused, " \
                          f"2^0.5*2^0.5 = {m.group(1)}"


def s_app_monitor(d):
    launch_menu(d, "Calculator", "Calculator")
    launch_menu(d, "System Monitor", "Monitor")
    m = d.g.wait_for(r"@@MONITOR procs=(\d+) cpus=(\d+) free_pages=(\d+)", timeout=20)
    since = d.g.mark()
    for _ in range(2):  # CPU time -> Memory -> PID
        d.g.type_text("s")
    d.g.wait_for(r"@@MONITOR procs=\d+ cpus=\d+ free_pages=\d+ sort=PID", timeout=10, since=since)
    w = window(d, "Monitor")
    r = [golden(d, "app-monitor", (w["x"], w["y"] + TITLE_H + 136, w["w"], 22))]
    found = None
    for _ in range(40):
        s2 = d.g.mark()
        d.g.key("down")
        mm = d.g.wait_for(r"@@MONITOR_SELECT pid=(\d+) name=(\S+)", timeout=10, since=s2)
        if mm.group(2) == "calculator":
            found = mm.group(1)
            break
    check(found, "the calculator process is not in the list")
    since = d.g.mark()
    d.g.key("delete")
    d.g.wait_for(rf"@@MONITOR_KILL pid={found} result=0", timeout=10, since=since)
    d.g.wait_for(r"@@CLIENT_GONE app=Calculator", timeout=20, since=since)
    since = d.g.mark()
    d.g.type_text("p")
    d.g.wait_for(r"@@MONITOR paused=1", timeout=10, since=since)
    close_all(d)
    return (f"{m.group(1)} processes on {m.group(2)} CPU(s), {m.group(3)} free pages; sorted by S (CPU, memory, "
            f"PID); Down selected the calculator (pid {found}), Delete ended it (its window closed); P paused; "
            + "; ".join(r))


def s_app_music(d):
    launch_menu(d, "Music", "Music")
    m = d.g.wait_for(r"@@MUSIC tracks=(\d+)", timeout=20)
    check(int(m.group(1)) >= 3, f"{m.group(1)} tracks")
    r = [win_golden_masked(d, "app-music", "Music")]
    since = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@MUSIC play index=0 path=/system/share/music/(\S+) ms=1500", timeout=20, since=since)
    d.g.wait_for(r"@@PLAY_FILE i=0 path=/system/share/music/", timeout=20, since=since)
    d.g.type_text(" ")
    d.g.wait_for(r"@@MUSIC paused=1", timeout=10, since=since)
    d.g.type_text(" ")
    d.g.wait_for(r"@@MUSIC paused=0", timeout=10, since=since)
    s_n = d.g.mark()
    d.g.type_text("n")
    # N stops the current track. Track 1 lasts 1.5 s, so under TCG it can end
    # by itself (and track 2 start) before the key arrives; then N skips track 2.
    skipped = int(d.g.wait_for(r"@@MUSIC stop index=(\d+)", timeout=10, since=s_n).group(1))
    if skipped == 0:
        d.g.wait_for(r"@@MUSIC play index=1 ", timeout=10, since=s_n)
        # track 2 plays to its end; the next one starts by itself
        d.g.wait_for(r"@@MUSIC end index=1 status=0", timeout=60, since=s_n)
        d.g.wait_for(r"@@MUSIC play index=2 ", timeout=10, since=s_n)
        d.g.type_text("x")
        d.g.wait_for(r"@@MUSIC stop index=2", timeout=10, since=s_n)
        how = "N skipped, track 2 played to its end (play exited 0) and track 3 followed, X stopped"
    else:
        check(skipped == 1, f"N stopped track index {skipped}")
        d.g.wait_for(r"@@MUSIC end index=0 status=0", timeout=10, since=since)
        d.g.wait_for(r"@@MUSIC play index=2 ", timeout=10, since=s_n)
        d.g.wait_for(r"@@MUSIC end index=2 status=0", timeout=60, since=s_n)
        how = ("track 1 played to its end (play exited 0) and track 2 followed before N arrived, N skipped to "
               "track 3, which played to its end")
    close_all(d)
    return "; ".join(r) + "; Enter played track 1 (play reported the file), Space paused and resumed, " + how


CODE_LINES = ["#include <stdio.h>", "/* demo */", "int main(void)", "{", "\tprintf(\"hi %d\\n\", 42);", "return 0;"]
CODE_TEXT = '#include <stdio.h>\n/* demo */\nint main(void)\n{\n    printf("hi %d\\n", 42);\n    return 0;\n}\n'


def s_app_code(d):
    launch_menu(d, "Code Editor", "Code")
    since = d.g.mark()
    for i, line in enumerate(CODE_LINES):
        if line.startswith("\t"):
            d.g.key("tab")
            line = line[1:]
        d.g.type_text(line + "\n")
    for _ in range(4):  # the auto-indent of the closing brace's line
        d.g.key("backspace")
    d.g.type_text("}\n")
    s2 = d.g.mark()
    d.g.key("ctrl", "s")
    d.g.wait_for(r"@@DIALOG kind=save", timeout=10, since=s2)
    d.g.type_text("hello.c\n")
    m = d.g.wait_for(r"@@NOTES_SAVE path=(\S+) result=0 len=(\d+) crc=(\w+)", timeout=20, since=s2)
    want_crc = f"{__import__('zlib').crc32(CODE_TEXT.encode()) & 0xFFFFFFFF:08x}"
    check((int(m.group(2)), m.group(3)) == (len(CODE_TEXT), want_crc),
          f"saved {m.group(2)} bytes crc {m.group(3)}, want {len(CODE_TEXT)} {want_crc}")
    time.sleep(0.5)
    r = win_golden_masked(d, "app-code", "Code")
    close_all(d)
    return (f"typed a C program (Tab, auto-indent kept the body's indentation), saved {m.group(1)} with Ctrl+S: "
            f"{m.group(2)} bytes, CRC {m.group(3)} = the expected text; colours after saving as .c; {r}")


def s_app_images(d):
    launch_menu(d, "Images", "Images")
    since = d.g.mark()
    d.g.key("ctrl", "o")
    d.g.wait_for(r"@@DIALOG kind=open", timeout=10, since=since)
    d.g.key("esc")
    d.g.wait_for(r"@@DIALOG_DONE result=cancel", timeout=10, since=since)
    since = d.g.mark()
    term(d, "open /system/share/images/aurora-alpha.png")
    d.g.wait_for(r"@@VIEWER_LOAD path=/system/share/images/aurora-alpha.png result=0", timeout=20, since=since)
    wait_focus(d, "Images", since)
    since = d.g.mark()
    d.g.type_text("1")
    d.g.wait_for(r"@@VIEWER_ZOOM zoom=100", timeout=10, since=since)
    r = win_golden_masked(d, "app-images", "Images")
    d.g.key("right")
    d.g.wait_for(r"@@VIEWER_LOAD path=/system/share/images/\S+ result=0", timeout=10, since=since)
    close_all(d)
    return f"Ctrl+O and Escape on the open dialog; opened from the Terminal; 1 = actual size, Right = next image; {r}"


def s_terminal_tabs(d):
    term(d, "cd /system")
    since = d.g.mark()
    d.g.key("ctrl", "t")
    d.g.wait_for(r"@@TERM_TAB n=2 cur=2 cwd=/system", timeout=10, since=since)
    d.terminal("pwd", r"@@TERM /system\s*$")
    d.terminal("cd /home")
    since = d.g.mark()
    d.g.key("ctrl", "pgup")
    d.g.wait_for(r"@@TERM_TAB n=2 cur=1 cwd=/system", timeout=10, since=since)
    # a program keeps running in tab 1 while tab 2 is used
    d.terminal("sleep 2")
    since = d.g.mark()
    d.g.key("ctrl", "pgdn")
    d.g.wait_for(r"@@TERM_TAB n=2 cur=2 cwd=/home", timeout=10, since=since)
    d.terminal("echo in-tab-two", r"@@TERM in-tab-two\s*$")
    d.g.wait_for(r"@@TERM \[sleep \(pid \d+\) exited with status 0\]", timeout=30, since=since)
    w = window(d, "Terminal")
    r = golden(d, "terminal-tabs", (w["x"], w["y"] + TITLE_H, 330, 26))
    since = d.g.mark()
    d.terminal("exit")
    d.g.wait_for(r"@@TERM_TAB n=1 cur=1 cwd=/system", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ctrl", "t")
    d.g.wait_for(r"@@TERM_TAB n=2 cur=2", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ctrl", "w")  # closes the tab, not the window
    d.g.wait_for(r"@@TERM_TAB n=1 cur=1", timeout=10, since=since)
    check(window(d, "Terminal"), "the window closed with a tab")
    close_all(d)
    return ("Ctrl+T opened a tab in the current folder, Ctrl+PgUp/PgDn switched, each tab kept its folder; "
            "`sleep 2` in tab 1 finished while tab 2 ran a command (its exit line arrived); `exit` and Ctrl+W "
            f"closed tabs, not the window; {r}")


def settings_region(d, index):
    """Settings > Language > Region with the keyboard: menu item `index` (0 en, 1 en-GB, 2 de)."""
    ctrl(d, "4", "Settings")
    cur = re.findall(r"@@SETTINGS tab=(\w+)", d.g.serial())[-1]
    order = ["Appearance", "Display", "Keyboard", "Language", "Accessibility", "Shortcuts", "Bluetooth", "About"]
    steps = order.index("Language") - order.index(cur)
    for _ in range(abs(steps)):
        s = d.g.mark()
        d.g.key("ctrl", "pgdn" if steps > 0 else "pgup")
        d.g.wait_for(r"@@SETTINGS tab=\w+", timeout=10, since=s)
    time.sleep(0.4)
    keys(d, "tab", n=3)  # the input method list -> button -> field -> Region
    since = d.g.mark()
    d.g.key("ret")
    keys(d, "down", n=index)
    d.g.key("ret")
    m = d.g.wait_for(r"@@SETTINGS_LOCALE name=(\S+) saved=1", timeout=10, since=since)
    close_focused(d)
    return m.group(1)


def s_i18n(d):
    term(d, "echo i18n > /home/i18n.txt")
    close_all(d)
    check(settings_region(d, 2) == "de", "Deutsch was not chosen")
    d.g.wait_for(r"@@LOCALE name=de", timeout=15)  # the menus follow
    # the Calculator in German: title, decimal comma, grouping
    since = d.g.mark()
    launch_menu(d, "Calculator", "Calculator")
    d.g.type_text("1234,5*1000\n")
    m = d.g.wait_for(r'@@CALC expr="1234,5\*1000" err=0 result="([^"]*)"', timeout=20, since=since)
    check(m.group(1) == "1.234.500", f"German result {m.group(1)}")
    d.g.type_text("1/0\n")
    d.g.wait_for(r'@@CALC expr="1/0" err=3 result="Division durch null"', timeout=10, since=since)
    r = [win_golden(d, "i18n-calculator-de", "Calculator")]
    close_all(d)
    # the Apps menu in German
    since = d.g.mark()
    d.g.key("f10")
    d.g.key("left")
    m = d.g.wait_for(r"@@MENU open=apps x=(\d+) y=(\d+) w=(\d+) h=(\d+)", timeout=10, since=since)
    x, y, w, h = (int(v) for v in m.groups())
    r.append(golden(d, "i18n-apps-menu-de", (x, y, w, h), settle=0.5))
    d.g.key("esc")
    # a date and a number in Files' preview
    ctrl(d, "2", "Files")
    since = d.g.mark()
    d.g.key("f5")
    d.g.wait_for(r"@@FILES path=/home entries=\d+", timeout=10, since=since)
    files_select(d, since, "i18n.txt")
    since = d.g.mark()
    d.g.key("spc")
    m = d.g.wait_for(r'@@FILES_PREVIEW_INFO "Text, (\d+) Byte, (\d\d\.\d\d\.\d{4}, \d\d:\d\d)"', timeout=10, since=since)
    d.g.key("esc")
    close_all(d)
    check(settings_region(d, 0) == "en", "English was not chosen again")
    d.g.wait_for(r"@@LOCALE name=en", timeout=15)
    close_all(d)
    return (f"Settings > Language > Region chose Deutsch with the keyboard (~/.locale); the menu bar followed; Calculator "
            f"titled Rechner computed 1234,5*1000 = 1.234.500 and said 'Division durch null'; Files showed "
            f"'{m.group(1)} Byte, {m.group(2)}'; back to English; " + "; ".join(r))


def s_print_ipp(d):
    import zlib
    import ipp_test_server
    import sounds
    pr = ipp_test_server.Printer()
    try:
        uri = f"ipp://10.0.2.2:{pr.port}/printers/aurora-test"
        term(d, f"lp -s {uri}", r"@@TERM lp: default printer")
        # a text file and a 144 KB binary one, compared with the host's copies byte for byte
        welcome = (env.ROOT / "initramfs/system/welcome.txt").read_bytes()
        d.terminal("lp /system/welcome.txt", r"@@TERM lp: request id is 1 \(\d+ bytes", timeout=60)
        tune = sounds.tune_wav(sounds.TUNES["Morning Bells"])
        d.terminal("lp /system/share/music/Morning-Bells.wav", r"@@TERM lp: request id is 2 \(\d+ bytes", timeout=120)
        # from Notes, keyboard only: Ctrl+P
        ctrl(d, "3", "Notes")
        since = d.g.mark()
        d.g.key("ctrl", "n")
        typed = "Printed from Notes\nsecond line"
        d.g.type_text(typed)
        d.g.key("ctrl", "p")
        m = d.g.wait_for(r"@@NOTES_PRINT ok=(\d) len=(\d+) crc=(\w+) msg=(.*)", timeout=60, since=since)
        check(m.group(1) == "1", f"printing from Notes failed: {m.group(4)}")
        # an unreachable printer is an error, not a hang
        term(d, f"lp -d ipp://10.0.2.2:1/printers/none /system/welcome.txt", r"@@TERM lp: cannot reach the printer",
                   timeout=60)
        close_all(d)
        check(not pr.errors, f"the test printer saw malformed requests: {pr.errors}")
        check(len(pr.jobs) == 3, f"{len(pr.jobs)} jobs reached the printer")
        j1, j2, j3 = pr.jobs
        check(j1["document"] == welcome, f"welcome.txt: {len(j1['document'])} bytes arrived, {len(welcome)} sent")
        check(j2["document"] == tune, f"the WAV: {len(j2['document'])} bytes arrived, {len(tune)} expected")
        check(j3["document"] == typed.encode(), f"Notes' text arrived as {j3['document'][:80]!r}")
        a = j1["attrs"]
        check((a["printer-uri"], a["document-format"], a["job-name"], j1["path"]) ==
              (uri, "text/plain", "welcome.txt", "/printers/aurora-test"), f"attributes {a}, path {j1['path']}")
        check(j2["attrs"]["document-format"] == "application/octet-stream", "the WAV was not sent as octet-stream")
        crcs = [f"{zlib.crc32(j['document']) & 0xFFFFFFFF:08x}" for j in pr.jobs]
        return (f"3 Print-Job requests (IPP/1.1 over HTTP) reached the host test printer byte-identical: welcome.txt "
                f"{len(welcome)} B (text/plain), Morning-Bells.wav {len(tune)} B (application/octet-stream), Notes' "
                f"text via Ctrl+P {len(typed)} B; CRCs {', '.join(crcs)}; requesting-user-name "
                f"{a['requesting-user-name']}; an unreachable printer was reported")
    finally:
        pr.stop()


def s_crash_report(d):
    # 1. a program faults three calls deep
    since = d.g.mark()
    term(d, "crash deep", r"@@TERM \[crash \(pid \d+\) killed by signal 11\]", timeout=60)
    m = d.g.wait_for(r"@@CRASH_REPORT seq=(\d+) name=crash sig=11 frames=(\d+) top=(\S+) path=(\S+)", timeout=30,
                     since=since)
    seq, path = m.group(1), m.group(4)
    fns = re.findall(rf"@@CRASH_FRAME seq={seq} i=(\d+) fn=(\S+)", d.g.serial()[since:])
    names = [f for _, f in fns]
    check(names[:4] == ["crash_level3", "crash_level2", "crash_level1", "main"], f"backtrace {names}")
    d.g.wait_for(r'@@NOTIFY n=\d+ app=CrashReporter title="crash quit unexpectedly"', timeout=20, since=since)
    s2 = d.g.mark()
    d.terminal(f"cat {path}", r"@@TERM\s+#2\s+0x[0-9a-f]+\s+crash_level1\+0x[0-9a-f]+", timeout=30)
    report = "\n".join(re.findall(r"@@TERM (.*)", d.g.serial()[s2:]))
    check("Signal:   11 (SIGSEGV)" in report and "write unmapped at 0" in report, f"report text:\n{report[:600]}")
    # 2. a GUI app dies of SIGABRT while it waits for input
    since = d.g.mark()
    launch_menu(d, "Calculator", "Calculator")
    pid = re.findall(r"@@LAUNCH program=calculator arg= result=0 pid=(\d+)", d.g.serial()[since:])[-1]
    term(d, f"/system/bin/kill -ABRT {pid}")
    m2 = d.g.wait_for(r"@@CRASH_REPORT seq=(\d+) name=calculator sig=6 frames=(\d+) top=(\S+) path=(\S+)", timeout=30,
                      since=since)
    fns2 = [f for _, f in re.findall(rf"@@CRASH_FRAME seq={m2.group(1)} i=(\d+) fn=(\S+)", d.g.serial()[since:])]
    # main() and app_main() end in tail calls (-O2), so ui_run sits right above the C start-up code
    check("ui_run" in fns2 and fns2[-1] == "_start", f"the calculator's backtrace {fns2}")
    close_all(d)
    return (f"`crash deep` (SIGSEGV): report {path} with the backtrace {' <- '.join(names[:4])} symbolized from "
            f"/system/symbols/crash.sym, a notification; the Calculator killed with SIGABRT: "
            f"{' <- '.join(fns2[:6])}")


def s_screen_reader(d):
    close_all(d)
    since = d.g.mark()
    d.g.key("ctrl", "alt", "s")
    d.g.wait_for(r"@@A11Y_WATCH app=ScreenReader on=1", timeout=30, since=since)
    said = []

    def hear(pattern, timeout=15):
        m = d.g.wait_for(r"@@SPEAK text=(" + pattern + r")\s*$", timeout=timeout, since=since)
        said.append(m.group(1))
        return m.group(1)
    hear(r"Screen reader on")
    # a window gets the focus; arrows move the Calculator's focus ring over its buttons
    launch_menu(d, "Calculator", "Calculator")
    hear(r"Calculator, window")
    d.g.key("down")
    hear(r"7, button")
    d.g.key("right")
    hear(r"8, button")
    # the menu bar from the keyboard
    d.g.key("f10")
    hear(r"About Aurora, menu item")
    d.g.key("down")
    hear(r"Settings\.\.\., menu item")
    d.g.key("esc")
    # Files: the focused list and its selected row
    ctrl(d, "2", "Files")
    hear(r"Files - /home, window")
    d.g.key("down")
    hear(r"Files, list, \S+")
    # a notification, a desktop switch
    term(d, 'notify "Battery low" "10 percent left"')
    hear(r"Notification\. Battery low: 10 percent left", timeout=30)
    d.g.key("ctrl", "alt", "2")
    hear(r"Desktop 2")
    d.g.key("ctrl", "alt", "1")
    hear(r"Desktop 1")
    # the spoken stream is in ~/.speech.log, in order
    s2 = d.g.mark()
    d.terminal("cat /home/.speech.log", r"@@TERM \d+ Desktop 1\s*$", timeout=30)
    logged = [ln.split(" ", 1)[1].rstrip() for ln in re.findall(r"@@TERM (\d+ .*)", d.g.serial()[s2:]) if " " in ln]
    it = iter(logged)  # what we heard is a subsequence of the log, in the same order
    check(all(x in it for x in said), f"~/.speech.log {logged} vs said {said}")
    since = d.g.mark()
    d.g.key("ctrl", "alt", "s")
    hear(r"Screen reader off")
    d.g.wait_for(r"@@CLIENT_GONE app=ScreenReader", timeout=20, since=since)
    close_all(d)
    return (f"Ctrl+Alt+S on/off; {len(said)} utterances in order, also in ~/.speech.log: " + " | ".join(said) +
            " (no speech synthesizer: the text stream is the output, D-2.4-11)")


def mail_fill_account(d, imap_port, smtp_port):
    import mail_test_server as ms
    since = d.g.mark()
    for i, v in enumerate([ms.USER, ms.PASSWORD, f"{ms.HOST}:{imap_port}", f"{ms.HOST}:{smtp_port}", "10.0.2.2"]):
        if i:
            d.g.key("tab")
        d.g.type_text(v)
    d.g.key("ret")
    return since


def s_app_mail(d):
    import zlib
    import mail_test_server as ms
    from tls_test import OPENSSL
    key, chain = ms.make_cert(SHOTS / "mail-certs", OPENSSL)
    srv = ms.MailServer(key, chain, ms.sample_inbox())
    try:
        # 1. the server's CA is not trusted yet: the Mail app refuses it
        launch_menu(d, "Mail", "Mail")
        d.g.wait_for(r"@@MAIL_VIEW account", timeout=20)
        since = mail_fill_account(d, srv.imap_port, srv.smtp_port)
        m = d.g.wait_for(r"@@MAIL_STATUS err=1 msg=(.*)", timeout=60, since=since)
        check("not trusted" in m.group(1), f"an untrusted server was not refused: {m.group(1)}")
        check(not srv.logins, f"credentials reached an untrusted connection: {srv.logins}")
        close_all(d)
        # 2. trust the test CA (as a user would add a CA), start again: the account is remembered
        term(d, "cp /system/etc/update/ca.pem /home/.mail-ca.pem")
        close_all(d)
        since = d.g.mark()
        launch_menu(d, "Mail", "Mail")
        d.g.wait_for(r"@@MAIL_STATUS err=0 msg=2 messages", timeout=60, since=since)
        items = re.findall(r'@@MAIL_ITEM seq=(\d+) from="([^"]*)" subject="([^"]*)"', d.g.serial()[since:])
        check([i[2] for i in items] == ["Lunch on Friday", "Nightly build passed"], f"inbox: {items}")
        r = [win_golden_masked(d, "app-mail-inbox", "Mail")]
        # 3. open the newest message (first row)
        since = d.g.mark()
        d.g.key("ret")
        m = d.g.wait_for(r"@@MAIL_OPEN seq=2 len=(\d+) crc=(\w+)", timeout=60, since=since)
        body = srv.inbox[1].partition(b"\r\n\r\n")[2]
        check((int(m.group(1)), m.group(2)) == (len(body), f"{zlib.crc32(body) & 0xFFFFFFFF:08x}"),
              f"message body {m.group(1)} bytes crc {m.group(2)}, host {len(body)}")
        r.append(win_golden_masked(d, "app-mail-message", "Mail"))
        # 4. reply (Ctrl+R): the text starts below the quote
        since = d.g.mark()
        d.g.key("ctrl", "r")
        d.g.wait_for(r"@@MAIL_VIEW compose", timeout=10, since=since)
        d.g.type_text("Thanks!")
        d.g.key("ctrl", "ret")
        m = d.g.wait_for(r"@@MAIL_SENT ok=(\d) ?(.*)", timeout=60, since=since)
        check(m.group(1) == "1", "the reply was not sent: " + d.g.serial()[since:][-400:])
        # 5. a new message whose text has a line starting with a dot
        since = d.g.mark()
        d.g.key("ctrl", "n")
        d.g.wait_for(r"@@MAIL_VIEW compose", timeout=10, since=since)
        d.g.type_text("grace@aurora.test")
        d.g.key("tab")
        d.g.type_text("Friday")
        d.g.key("tab")
        text = "Noon is fine.\n.see you there\nAda"
        for i, ln in enumerate(text.split("\n")):
            if i:
                d.g.key("ret")
            d.g.type_text(ln)
        d.g.key("ctrl", "ret")
        m = d.g.wait_for(r"@@MAIL_SENT ok=1 to=grace@aurora.test len=(\d+) crc=(\w+)", timeout=60, since=since)
        time.sleep(0.5)
        check(len(srv.sent) == 2, f"the server received {len(srv.sent)} messages")
        frm, rcpt, data = srv.sent[1]
        head, _, sent_body = data.partition(b"\r\n\r\n")
        want = text.replace("\n", "\r\n").encode() + b"\r\n"
        check(sent_body == want, f"body on the server {sent_body!r}, typed {want!r}")
        check(b"Subject: Friday\r\n" in head and rcpt == ["<grace@aurora.test>"] and frm == f"<{ms.USER}>",
              f"envelope {frm} {rcpt}, headers {head[:200]!r}")
        reply = srv.sent[0][2]
        check(b"Subject: Re: Nightly build passed" in reply and b"> All 42 suites passed." in reply
              and b"Thanks!" in reply and srv.sent[0][1] == ["<ci@aurora.test>"], f"reply {reply[:300]!r}")
        close_all(d)
        return ("an untrusted certificate was refused before any credential was sent; with the test CA trusted: "
                f"LOGIN, 2 messages listed, message 2 fetched byte-identical ({len(body)} bytes); a reply and a new "
                f"message sent over SMTPS (AUTH PLAIN), the second body arrived byte-identical incl. a dot-stuffed "
                f"line; logins {srv.logins}; " + "; ".join(r))
    finally:
        srv.stop()


DESKTOP = [
    ("wm-desktops", s_wm_desktops),
    ("wm-snap-tile", s_wm_snap_tile),
    ("notifications", s_notifications),
    ("search-index", s_search_index),
    ("files-preview", s_files_preview),
    ("files-snapshots", s_files_snapshots),
    ("app-calculator", s_app_calculator),
    ("app-monitor", s_app_monitor),
    ("app-music", s_app_music),
    ("app-code", s_app_code),
    ("app-images", s_app_images),
    ("app-mail", s_app_mail),
    ("terminal-tabs", s_terminal_tabs),
    ("i18n", s_i18n),
    ("print-ipp", s_print_ipp),
    ("crash-report", s_crash_report),
    ("screen-reader", s_screen_reader),
]


def main():
    global UPDATE
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--update-goldens", action="store_true")
    ap.add_argument("--smp", type=int, default=None)
    args = ap.parse_args()
    UPDATE = args.update_goldens
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing; run 'python tools/build.py build --variant test'")
    SHOTS.mkdir(parents=True, exist_ok=True)
    results = []

    def record(name, fn, arg):
        t0 = time.time()
        try:
            detail = fn(arg)
            results.append({"test": name, "result": "pass", "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name} ({time.time() - t0:.0f} s): {detail}", flush=True)
            return True
        except Exception as e:  # noqa: BLE001 - every failure is reported
            msg = f"{type(e).__name__}: {e}" if not isinstance(e, GuestError) else str(e)
            results.append({"test": name, "result": "fail", "detail": msg.splitlines()[0] if msg else "",
                            "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {msg[:2000]}", flush=True)
            return False

    wanted = [n for n, _ in DESKTOP if not args.only or n in args.only]
    if wanted:
        disk = SHOTS / "data.img"  # a fresh 32 MiB data disk: /home on PFS (snapshots need it)
        with open(disk, "wb") as fh:
            fh.truncate(32 << 20)
        g = Guest(IMG, memory="512M", name="desktop24", keep_dir=OUT / "desktop24-guest", smp=args.smp,
                  data_disk=str(disk), network=True)  # network: the Mail and print servers on the host
        try:
            g.start()
            d = Desktop(g)
            d.boot()
            g.wait_for(r"@@FOCUS id=1 app=Welcome", timeout=60, since=0)
            g.key("ret")
            g.wait_for(r"@@WIN_CLOSE id=1", timeout=10, since=0)
            for name, fn in DESKTOP:
                if name not in wanted:
                    continue
                if not record(name, fn, d):
                    try:
                        g.screendump(SHOTS / f"fail-{name}.png")
                        for _ in range(3):
                            g.key("esc")
                        close_all(d)
                    except Exception:  # noqa: BLE001
                        pass
                if not g.alive() or "LOCKDEP:" in g.serial() or "AURORA_PANIC" in g.serial():
                    results.append({"test": "guest", "result": "fail", "detail": "guest died, panic or LOCKDEP",
                                    "seconds": 0})
                    break
        finally:
            g.stop()
    (OUT / "desktop24.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if r["result"] != "pass"]
    print(f"desktop24: {len(results) - len(failed)}/{len(results)} passed")
    sys.exit(1 if failed or not results else 0)


if __name__ == "__main__":
    main()
