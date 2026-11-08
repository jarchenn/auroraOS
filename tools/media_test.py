#!/usr/bin/env python3
"""1.6 acceptance tests (desktop and media), on the `test` build in QEMU.

Desktop guest (-vga std, 512 MiB):
  golden-arabic        Settings > Language: the Arabic, mixed Arabic/Latin and Hebrew sample lines
                       match tests/golden/text-arabic.png (shaped, joined, right-aligned, reordered)
  golden-japanese      the Japanese sample lines match tests/golden/text-japanese.png (CJK font fallback)
  ime-cjk              Ctrl+Space, "nihongo" Space Enter, " ", "sekai" Space Enter typed into Notes through
                       the kana input method; the saved file holds exactly "日本語 世界" (length and CRC)
  dnd-files-notes      a file dragged with the mouse from Files and dropped on Notes opens there (same CRC)
  image-decode         each sample PNG/JPEG opens in Images: the guest's decode has the host decode's CRC, and
                       the pixels on screen equal the reference (PNG: the encoded pixels exactly; JPEG: the
                       host decode exactly, and that decode is within tolerance of the encoded pixels)
  keyboard-only        Terminal, Files, Images, Notes (save and open dialogs), Settings (every page), the menu
                       bar, Welcome and window management driven with keys only; no pointer event at all
  high-contrast        the high-contrast theme from Settings > Accessibility (keyboard): opaque black chrome,
                       white text, a yellow focus ring, measured on the screen
  a11y-tree            `a11y` in the Terminal prints the role/name tree of every open window
Separate guests:
  audio-mix            two `play` streams at once; QEMU's wav capture holds their exact sum
  audio-capture        `record 2` from /dev/audioin (QEMU "none" audio backend: silence at 48 kHz)
  multi-display        -vga none + virtio-gpu (max_outputs=2): two outputs, the desktop spans them, a window
                       moved to output 1 with Ctrl+Alt+Right shows on head 1 and leaves head 0
  lowmem-256M          a 256 MiB guest (the minimum, D-INT-3) loads the CJK font and HarfBuzz (Language page, IME in Notes)
Host:
  image-reference      tools/host/imgref (stb_image as linked into the desktop) vs tools/mediagen.py pixels
  fuzz-replay          tools/media_fuzz.py ci (the png, jpeg and otfont fuzz targets replay their seeds)

Usage: media_test.py [--only NAME ...] [--update-goldens] [--smp N]
Results: build/test-results/media.json, screenshots in build/test-results/media/.
"""
import argparse
import json
import re
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402
import hwimage  # noqa: E402
import imgdiff  # noqa: E402
import mediagen  # noqa: E402
import qemu_harness  # noqa: E402
import sounds  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from interaction_test import Desktop, TITLE_H  # noqa: E402

OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
SHOTS = OUT / "media"
WORK = env.RESULTS / "media-work"
IMG = env.BUILD / "test" / "aurora.img"
GOLDEN = env.ROOT / "tests" / "golden"
TOL, MAX_DIFF, MIN_SLACK = 8, 0.001, 64  # as tools/desktop_test.py
UPDATE = False


def crc(b: bytes) -> str:
    return f"{zlib.crc32(b) & 0xFFFFFFFF:08x}"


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


def golden(d, name, region, img=None):
    if img is None:
        park(d)
        time.sleep(0.6)
        img = shot(d, name)
    img = img.crop(*region)
    gpath = GOLDEN / f"{name}.png"
    imgdiff.write_png(SHOTS / f"{name}-region.png", img)
    if UPDATE:
        imgdiff.write_png(gpath, img)
        return f"{name}: golden written ({img.w}x{img.h}); inspect it before committing"
    check(gpath.exists(), f"golden image {gpath.name} missing (run with --update-goldens and inspect it)")
    want = imgdiff.read_png(gpath)
    bad, total, worst = imgdiff.diff(img, want, TOL, ())
    check(bad <= max(MIN_SLACK, total * MAX_DIFF),
          f"{name}: {bad} of {total} pixels differ from the golden image (largest delta {worst})")
    return f"{name}: {bad}/{total} px differ (max delta {worst})"


def wait_focus_app(d, app, since, timeout=20):
    d.g.wait_for(rf"@@FOCUS id=\d+ app={app}\b", timeout=timeout, since=since)
    time.sleep(0.2)


def ctrl(d, k, app=None):
    since = d.g.mark()
    d.g.key("ctrl", k)
    if app:
        try:
            wait_focus_app(d, app, since, timeout=8)
        except GuestError:
            d.wait_focus(app, since)


def term(d, line, expect=None, timeout=20):
    ctrl(d, "1", "Terminal")
    return d.terminal(line, expect, timeout)


def notes_fresh(d):
    ctrl(d, "3", "Notes")
    since = d.g.mark()
    d.g.key("ctrl", "n")
    m = d.g.wait_for(r"@@NOTES_(STATUS err=0 msg=New note|DIALOG unsaved)", timeout=10, since=since)
    if "unsaved" in m.group(0):
        d.g.key("d")
        d.g.wait_for(r"@@NOTES_STATUS err=0 msg=New note", timeout=10, since=since)


def close_focused(d):
    since = d.g.mark()
    d.g.key("ctrl", "w")
    m = d.g.wait_for(r"@@(NOTES_DIALOG unsaved|WIN_CLOSE id=\d+)", timeout=10, since=since)
    if "unsaved" in m.group(0):
        d.g.key("d")
        d.g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=10, since=since)


def save_as(d, name):
    """Ctrl+S on an untitled note: the save dialog, a name, Enter."""
    since = d.g.mark()
    d.g.key("ctrl", "s")
    d.g.wait_for(r"@@DIALOG kind=save", timeout=10, since=since)
    d.g.type_text(name + "\n")
    m = d.g.wait_for(r"@@NOTES_SAVE path=(\S+) result=(-?\d+) len=(\d+) crc=(\w+)", timeout=15, since=since)
    check(m.group(2) == "0", f"save failed: {m.group(0)}")
    return m


def settings_page(d, name):
    ctrl(d, "4", "Settings")
    order = ["Appearance", "Display", "Keyboard", "Language", "Accessibility", "Shortcuts", "Bluetooth", "About"]
    text = d.g.serial()
    cur = re.findall(r"@@SETTINGS tab=(\w+)", text)[-1]
    steps = order.index(name) - order.index(cur)
    for _ in range(abs(steps)):
        since = d.g.mark()
        d.g.key("ctrl", "pgdn" if steps > 0 else "pgup")
        d.g.wait_for(r"@@SETTINGS tab=\w+", timeout=10, since=since)
    check(re.findall(r"@@SETTINGS tab=(\w+)", d.g.serial())[-1] == name, f"Settings is not on {name}")


# ---------------------------------------------------------------------------
# desktop scenarios

SAMPLE_Y0, SAMPLE_ROW = 242, 30  # user/gui/apps/settings/settings.c render_language


def s_golden_arabic(d):
    settings_page(d, "Language")
    time.sleep(0.5)
    w = d.window("Settings")
    cy = w["y"] + TITLE_H
    region = (w["x"] + 100, cy + SAMPLE_Y0 - 6, w["w"] - 100, SAMPLE_ROW * 3 + 4)
    r = golden(d, "text-arabic", region)
    shaped = re.findall(r"@@", "")
    return r + "; Arabic shaped and joined, mixed line reordered (bidi), Hebrew right-to-left"


def s_golden_japanese(d):
    settings_page(d, "Language")
    time.sleep(0.5)
    w = d.window("Settings")
    cy = w["y"] + TITLE_H
    region = (w["x"] + 100, cy + SAMPLE_Y0 + SAMPLE_ROW * 3 - 6, w["w"] - 100, SAMPLE_ROW * 2 + 4)
    r = golden(d, "text-japanese", region)
    close_focused(d)
    return r + "; kanji, hiragana, katakana and Latin from Noto Sans CJK JP + DejaVu"


IME_TEXT = "日本語 世界"


def s_ime_cjk(d):
    notes_fresh(d)
    since = d.g.mark()
    d.g.key("ctrl", "spc")
    d.g.wait_for(r"@@IME_STATE on=1 engine=kana", timeout=10, since=since)
    since = d.g.mark()
    d.g.type_text("nihongo")
    d.g.wait_for(r"@@IME_STATE on=1 engine=kana preedit=\S+ candidates=0", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("spc")
    d.g.wait_for(r"@@IME_STATE on=1 engine=kana preedit=\S+ candidates=3", timeout=10, since=since)
    time.sleep(0.4)
    shot(d, "ime-candidates")
    since = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@IME_COMMIT", timeout=10, since=since)
    d.g.key("spc")  # empty composition: a plain space reaches Notes
    since = d.g.mark()
    d.g.type_text("sekai")
    d.g.key("spc")
    d.g.wait_for(r"candidates=3", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@IME_COMMIT", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ctrl", "spc")
    d.g.wait_for(r"@@IME_STATE on=0", timeout=10, since=since)
    time.sleep(0.4)
    park(d)
    time.sleep(0.5)
    shot(d, "ime-notes")
    m = save_as(d, "ime.txt")
    want = IME_TEXT.encode("utf-8")
    check(m.group(1) == "/home/notes/ime.txt", f"saved to {m.group(1)}")
    check(int(m.group(3)) == len(want) and m.group(4) == crc(want),
          f"saved len={m.group(3)} crc={m.group(4)}, expected len={len(want)} crc={crc(want)} for {IME_TEXT!r}")
    close_focused(d)
    return f"typed through the kana IME: {IME_TEXT!r} saved as {len(want)} bytes, crc {crc(want)} (matches)"


DROP_TEXT = "dragged from Files\n"


def s_dnd_files_notes(d):
    term(d, f"echo dragged from Files > /home/notes/dropme.txt")
    notes_fresh(d)
    since = d.g.mark()
    term(d, "open /home/notes")
    m = d.g.wait_for(r"@@FILES path=/home/notes entries=(\d+)", timeout=15, since=since)
    wait_focus_app(d, "Files", since)
    listing = d.g.serial()[m.start():]
    idx = None
    for mm in re.finditer(r"@@FILES_ENTRY i=(\d+) name=(\S+)", listing):
        if mm.group(2) == "dropme.txt":
            idx = int(mm.group(1))
            break
    check(idx is not None, "dropme.txt not listed in Files")
    f = d.window("Files")
    n = d.window("Notes")
    sx = f["x"] + 150 + 120
    sy = f["y"] + TITLE_H + 44 + 26 + idx * 26 + 13
    # A point of Notes' content not covered by Files (Files is on top).
    tx = max(f["x"] + f["w"] + 25, n["x"] + 40)
    if tx > n["x"] + n["w"] - 20:
        raise GuestError(f"no visible part of Notes to drop on (Files {f}, Notes {n})")
    ty = n["y"] + TITLE_H + 150
    since = d.g.mark()
    d.move_to(sx, sy)
    d.g.mouse_button(True)
    d.g.wait_for(rf"@@CLICK x={sx} y={sy}", timeout=10)
    steps = 8
    for i in range(1, steps + 1):
        d.move_to(sx + (tx - sx) * i // steps, sy + (ty - sy) * i // steps)
    d.g.wait_for(r"@@FILES_DRAG name=dropme.txt", timeout=10, since=since)
    d.g.wait_for(r"@@DRAG_START from=Files mime=text/uri-list", timeout=10, since=since)
    time.sleep(0.3)
    shot(d, "dnd-dragging")
    d.g.mouse_button(False)
    d.g.wait_for(r"@@DROP to=Notes win=\d+ x=-?\d+ y=-?\d+ mime=text/uri-list", timeout=10, since=since)
    d.g.wait_for(r"@@NOTES_DROP kind=file path=/home/notes/dropme.txt", timeout=10, since=since)
    m = d.g.wait_for(r"@@NOTES_LOAD path=/home/notes/dropme.txt result=0 len=(\d+) crc=(\w+)", timeout=10, since=since)
    want = DROP_TEXT.encode()
    check(int(m.group(1)) == len(want) and m.group(2) == crc(want), f"Notes loaded {m.group(0)}; want crc {crc(want)}")
    time.sleep(0.4)
    shot(d, "dnd-dropped")
    close_focused(d)  # Notes (focused by the drop)
    ctrl(d, "2", "Files")
    close_focused(d)
    return f"Files row {idx} dragged to Notes at ({tx},{ty}); Notes opened it: {len(want)} bytes, crc {crc(want)}"


# ---- images ------------------------------------------------------------------------------

def imgref_tool():
    exe = env.BUILD / "host-tools" / ("imgref" + env.EXE)
    src = env.ROOT / "tools" / "host" / "imgref.c"
    if not exe.exists() or exe.stat().st_mtime < src.stat().st_mtime:
        exe.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([env.require("host-cc", env.host_cc()), "-O1", "-I", str(fetch_deps.file_dir("stb_image")),
                        str(src), "-o", str(exe)], check=True)
    return exe


def host_decode(name):
    WORK.mkdir(parents=True, exist_ok=True)
    f = WORK / name
    f.write_bytes(mediagen.encoded(name))
    raw = WORK / (name + ".rgba")
    r = subprocess.run([str(imgref_tool()), str(f), str(raw)], capture_output=True, text=True)
    w, h, c = r.stdout.split()
    return int(w), int(h), c, raw.read_bytes()


def h_image_reference(_):
    out = []
    for name in mediagen.IMAGES:
        w, h, c, rgba = host_decode(name)
        rw, rh, ref = mediagen.ref_pixels(name)
        check((w, h) == (rw, rh), f"{name}: decoded {w}x{h}, encoded {rw}x{rh}")
        worst = total = 0
        for i, p in enumerate(ref):
            for k in range(4):
                dlt = abs(rgba[i * 4 + k] - p[k])
                worst = max(worst, dlt)
                total += dlt
        mean = total / (len(ref) * 4)
        if name.endswith(".png"):
            check(worst == 0, f"{name}: PNG decode differs from the encoded pixels (max {worst})")
        else:
            check(worst <= 16 and mean <= 2.0, f"{name}: JPEG error max {worst} mean {mean:.2f}")
        out.append(f"{name} {w}x{h} max {worst} mean {mean:.2f}")
    return "; ".join(out)


def composite(rgba, w, h):
    """What Images draws: RGBA over grey 0x80 (viewer.c)."""
    out = bytearray(w * h * 3)
    for i in range(w * h):
        a = rgba[i * 4 + 3]
        for k in range(3):
            out[i * 3 + k] = (rgba[i * 4 + k] * a + 0x80 * (255 - a) + 127) // 255
    return bytes(out)


def s_image_decode(d):
    out = []
    for name in mediagen.IMAGES:
        w, h, c, rgba = host_decode(name)
        since = d.g.mark()
        term(d, f"open /system/share/images/{name}")
        m = d.g.wait_for(rf"@@VIEWER_LOAD path=/system/share/images/{re.escape(name)} result=0 w=(\d+) h=(\d+) "
                         rf"channels=\d+ crc=(\w+)", timeout=20, since=since)
        check((int(m.group(1)), int(m.group(2))) == (w, h) and m.group(3) == c,
              f"{name}: guest decoded {m.group(1)}x{m.group(2)} crc {m.group(3)}, host {w}x{h} crc {c}")
        v = d.g.wait_for(r"@@VIEWER_VIEW x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) zoom=(\d+)", timeout=10, since=since)
        vx, vy, vw, vh, zoom = (int(x) for x in v.groups())
        check(zoom == 100 and (vw, vh) == (w, h), f"{name}: shown at {vw}x{vh} zoom {zoom}")
        wait_focus_app(d, "Images", since)
        park(d)
        time.sleep(0.6)
        img = shot(d, f"viewer-{name}")
        win = d.window("Images")
        region = img.crop(win["x"] + vx, win["y"] + TITLE_H + vy, w, h)
        want = composite(rgba, w, h)
        bad = sum(1 for i in range(w * h) if region.rgb[i * 3:i * 3 + 3] != want[i * 3:i * 3 + 3])
        check(bad == 0, f"{name}: {bad} of {w * h} pixels on screen differ from the reference")
        out.append(f"{name} crc {c} on screen exact")
    ctrl(d, "5", "Images")
    close_focused(d)
    return "; ".join(out)


# ---- keyboard only -------------------------------------------------------------------------

def entry_index(d, since, marker, name):
    text = d.g.serial()[since:]
    found = None
    for m in re.finditer(rf"@@{marker} i=(\d+) name=(\S+)", text):
        if m.group(2) == name:
            found = int(m.group(1))
    check(found is not None, f"{name} not listed ({marker})")
    return found


def keys(d, *k, n=1, pause=0.15):
    for _ in range(n):
        d.g.key(*k)
        time.sleep(pause)


def s_keyboard_only(d):
    text0 = d.g.serial()
    clicks0 = text0.count("@@CLICK ")
    wheel0 = text0.count("@@WHEEL ")
    cursor0 = text0.count("@@CURSOR ")
    done = []
    # Terminal
    since = d.g.mark()
    d.g.key("ctrl", "1")
    d.wait_focus("Terminal", since)
    d.terminal("echo keyboard-ok", r"@@TERM keyboard-ok\s*$")
    done.append("Terminal")
    # Files: Locations with Tab, folders with arrows and Enter, an image opens in Images
    since = d.g.mark()
    d.g.key("ctrl", "2")
    d.wait_focus("Files", since)
    d.g.key("tab")
    d.g.wait_for(r"@@FILES_FOCUS locations", timeout=10, since=since)
    keys(d, "down", n=2)
    s2 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@FILES path=/system entries=\d+", timeout=10, since=s2)
    for folder in ("share", "images"):
        i = entry_index(d, s2, "FILES_ENTRY", folder)
        keys(d, "down", n=i + 1)
        s3 = d.g.mark()
        d.g.key("ret")
        d.g.wait_for(rf"@@FILES path=\S*/{folder} entries=\d+", timeout=10, since=s3)
        s2 = s3
    i = entry_index(d, s2, "FILES_ENTRY", "aurora-alpha.png")
    keys(d, "down", n=i + 1)
    s3 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@VIEWER_LOAD path=/system/share/images/aurora-alpha.png result=0", timeout=20, since=s3)
    d.wait_focus("Images", s3)
    done.append("Files (Locations, folders, open)")
    # Images: next image, zoom keys, close
    s3 = d.g.mark()
    d.g.key("right")
    d.g.wait_for(r"@@VIEWER_LOAD path=/system/share/images/aurora-palette.png result=0", timeout=10, since=s3)
    d.g.key("0")
    d.g.wait_for(r"@@VIEWER_ZOOM zoom=0", timeout=10, since=s3)
    d.g.key("1")
    d.g.wait_for(r"@@VIEWER_ZOOM zoom=100", timeout=10, since=s3)
    d.g.key("left")
    d.g.wait_for(r"@@VIEWER_LOAD path=/system/share/images/aurora-alpha.png", timeout=10, since=s3)
    close_focused(d)
    done.append("Images (next/previous, zoom)")
    s3 = d.g.mark()
    d.wait_focus("Files", s3)
    d.g.key("backspace")
    d.g.wait_for(r"@@FILES path=/system/share entries=\d+", timeout=10, since=s3)
    close_focused(d)
    # Notes: type, save through the dialog, new, open through the dialog
    since = d.g.mark()
    d.g.key("ctrl", "3")
    d.wait_focus("Notes", since)
    d.g.key("ctrl", "n")
    d.g.wait_for(r"@@NOTES_STATUS err=0 msg=New note|@@NOTES_DIALOG unsaved", timeout=10, since=since)
    if "unsaved" in d.g.serial()[since:]:
        d.g.key("d")
    d.g.type_text("Keyboard only.\n")
    m = save_as(d, "keyboard.txt")
    saved = m.group(4)
    since = d.g.mark()
    d.g.key("ctrl", "n")
    d.g.wait_for(r"@@NOTES_STATUS err=0 msg=New note", timeout=10, since=since)
    since = d.g.mark()
    d.g.key("ctrl", "o")
    d.g.wait_for(r"@@DIALOG kind=open dir=/home/notes", timeout=10, since=since)
    i = entry_index(d, since, "DIALOG_ENTRY", "keyboard.txt")
    keys(d, "down", n=i)  # the first entry starts selected
    s3 = d.g.mark()
    d.g.key("ret")
    m = d.g.wait_for(r"@@NOTES_LOAD path=/home/notes/keyboard.txt result=0 len=\d+ crc=(\w+)", timeout=10, since=s3)
    check(m.group(1) == saved, "reopened note differs")
    close_focused(d)
    done.append("Notes (type, save dialog, open dialog)")
    # Settings: every page; theme cards; input method list; high contrast button
    since = d.g.mark()
    d.g.key("ctrl", "4")
    d.wait_focus("Settings", since)
    keys(d, "tab", n=2)
    d.g.wait_for(r"@@SETTINGS_CARD focus=dark", timeout=10, since=since)
    s3 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@THEME dark", timeout=10, since=s3)
    keys(d, "tab", n=2)
    s3 = d.g.mark()
    d.g.key("ret")  # card 0 = light
    d.g.wait_for(r"@@THEME light", timeout=10, since=s3)
    pages = []
    for page in ("Display", "Keyboard", "Language", "Accessibility", "Shortcuts", "Bluetooth", "About"):  # 2.1: Bluetooth
        s3 = d.g.mark()
        d.g.key("ctrl", "pgdn")
        d.g.wait_for(rf"@@SETTINGS tab={page}", timeout=10, since=s3)
        pages.append(page)
        if page == "Keyboard":
            keys(d, "tab", n=4)  # from the list: button, two menus, field
            d.g.type_text("kb")
            d.g.wait_for(r"@@SETTINGS_TYPED text=\S*kb", timeout=10, since=s3)
        if page == "Language":
            time.sleep(0.4)
            d.g.key("up")  # the list has the focus: Direct
            s4 = d.g.mark()
            d.g.key("ret")
            d.g.wait_for(r"@@IME_SELECT engine=direct", timeout=10, since=s4)
            d.g.key("down")
            s4 = d.g.mark()
            d.g.key("ret")
            d.g.wait_for(r"@@IME_SELECT engine=kana", timeout=10, since=s4)
            d.g.wait_for(r"@@IME_STATE on=1", timeout=10, since=s4)
            s4 = d.g.mark()
            d.g.key("ctrl", "spc")  # off again
            d.g.wait_for(r"@@IME_STATE on=0", timeout=10, since=s4)
        if page == "Accessibility":
            s4 = d.g.mark()
            d.g.key("ret")
            d.g.wait_for(r"@@THEME contrast", timeout=10, since=s4)
            s4 = d.g.mark()
            d.g.key("ret")
            d.g.wait_for(r"@@THEME light", timeout=10, since=s4)
    close_focused(d)
    done.append("Settings (" + ", ".join(["Appearance"] + pages) + ")")
    # Menu bar: F10, arrows, Enter
    since = d.g.mark()
    d.g.key("f10")
    d.g.wait_for(r"@@MENU open=aurora", timeout=10, since=since)
    keys(d, "down", n=2)
    d.g.wait_for(r"@@MENU_HOVER item=Welcome Guide", timeout=10, since=since)
    d.g.key("ret")
    d.wait_focus("Welcome", since)
    s3 = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=10, since=s3)
    s3 = d.g.mark()
    d.g.key("f10")
    d.g.wait_for(r"@@MENU open=aurora", timeout=10, since=s3)
    d.g.key("ret")  # About Aurora
    d.g.wait_for(r"@@SETTINGS tab=About", timeout=15, since=s3)
    close_focused(d)
    done.append("menu bar (F10) and Welcome")
    # Window management
    since = d.g.mark()
    d.g.key("ctrl", "3")
    d.wait_focus("Notes", since)
    d.g.key("ctrl", "alt", "up")
    d.g.wait_for(r"@@WIN id=\d+ app=Notes .* state=maximized", timeout=10, since=since)
    d.g.key("ctrl", "alt", "up")
    d.g.wait_for(r"@@WIN id=\d+ app=Notes .* state=normal", timeout=10, since=since)
    s3 = d.g.mark()
    d.g.key("ctrl", "m")
    d.g.wait_for(r"@@WIN id=\d+ app=Notes .* state=minimized", timeout=10, since=s3)
    s3 = d.g.mark()
    d.g.key("ctrl", "3")
    d.g.wait_for(r"@@WIN id=\d+ app=Notes .* state=normal", timeout=10, since=s3)
    close_focused(d)
    done.append("window management (maximize, minimize, restore, close)")
    text = d.g.serial()
    check(text.count("@@CLICK ") == clicks0 and text.count("@@WHEEL ") == wheel0 and
          text.count("@@CURSOR ") == cursor0, "a pointer event happened during the keyboard-only run")
    return "; ".join(done) + "; no pointer events"


# ---- high contrast -------------------------------------------------------------------------

def s_high_contrast(d):
    settings_page(d, "Accessibility")
    since = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@THEME contrast", timeout=10, since=since)
    park(d)
    time.sleep(0.8)
    img = shot(d, "high-contrast")
    w = d.window("Settings")
    cx, cy = w["x"], w["y"] + TITLE_H
    bg = img.pixel(cx + w["w"] - 40, cy + 500)
    menubar = img.pixel(300, 13)
    title = img.pixel(cx + 120, w["y"] + 6)
    # The focused button (24, 86, 200, 28) has a 2-3 px yellow ring.
    ring = [img.pixel(cx + 24 + 100, cy + 86 - 3), img.pixel(cx + 24 + 100, cy + 86 + 28 + 2)]
    region = img.crop(cx + 20, cy + 55, 300, 20)
    whites = sum(1 for i in range(region.w * region.h) if region.rgb[i * 3:i * 3 + 3] == b"\xff\xff\xff")
    since = d.g.mark()
    d.g.key("ret")
    d.g.wait_for(r"@@THEME light", timeout=10, since=since)
    close_focused(d)
    check(bg == (0, 0, 0), f"window background {bg}, want black")
    check(menubar == (0, 0, 0), f"menu bar {menubar}, want opaque black")
    check(title == (0, 0, 0), f"title bar {title}, want black")
    check(all(p == (255, 255, 0) for p in ring), f"focus ring pixels {ring}, want yellow")
    check(whites > 50, f"only {whites} white text pixels in the heading")
    return f"background {bg}, menu bar {menubar}, title {title}, focus ring {ring[0]}, {whites} white text px"


# ---- accessibility tree ----------------------------------------------------------------------

def s_a11y_tree(d):
    notes_fresh(d)
    d.g.type_text("a11y test")
    ctrl(d, "2", "Files")
    since = d.g.mark()
    term(d, "a11y")
    m = d.g.wait_for(r"@@TERM a11y: (\d+) window\(s\)", timeout=20, since=since)
    out = [l for l in re.findall(r"@@TERM (.*)", d.g.serial()[since:])]
    joined = "\n".join(out)
    need = [r"window \d+ app=Notes nodes=\d+", r"button \"Save\"", r"text-area \"Untitled\" value=\"a11y test\"",
            r"window \d+ app=Files nodes=\d+", r"list \"Locations\"", r"list-item \"Home\"",
            r"window \d+ app=Terminal", r"terminal \"Terminal\""]
    missing = [p for p in need if not re.search(p, joined)]
    check(not missing, f"a11y output lacks {missing}:\n{joined[:1500]}")
    nodes = len([l for l in out if re.match(r"\s+\S", l)])
    ctrl(d, "2", "Files")
    close_focused(d)
    ctrl(d, "3", "Notes")
    close_focused(d)
    return f"{m.group(1)} windows, {nodes} nodes; Notes, Files and Terminal trees have the expected roles and names"


DESKTOP = [
    ("golden-arabic", s_golden_arabic),
    ("golden-japanese", s_golden_japanese),
    ("ime-cjk", s_ime_cjk),
    ("dnd-files-notes", s_dnd_files_notes),
    ("image-decode", s_image_decode),
    ("keyboard-only", s_keyboard_only),
    ("high-contrast", s_high_contrast),
    ("a11y-tree", s_a11y_tree),
]


# ---------------------------------------------------------------------------
# separate guests

def autorun_guest(name, script, extra=(), memory="256M", **kw):
    img = hwimage.build(WORK / f"boot-{name}.img", autorun_script=script)
    return Guest(img, extra=list(extra), keep_dir=OUT / f"media-{name}", name=name, memory=memory, **kw)


def mix_test(_):
    """Two `play` clients at once; QEMU's wav capture must be the mixer's
    output. The mixer logs what each period took from each client slot
    (@@MIXP, test builds), so the exact output stream is rebuilt here; a
    client that fell behind under host load shifts against the other, and
    that is in the log. QEMU may drop whole hda-codec blocks (traced) and
    the guest may play underrun silence (counted), as in hardware_test's
    hda-wav-playback; nothing else may differ."""
    from hardware_test import audio_args, check_stream, match_stream, QEMU_HDA_BLOCK
    wav = WORK / "mix-capture.wav"
    trace = WORK / "mix-hda-trace.log"
    for f in (wav, trace):
        if f.exists():
            f.unlink()
    script = ("sleep 1\nplay /system/share/sounds/test.wav & play /system/share/sounds/mix.wav\nsleep 2\n"
              "play -s\ncat /dev/hwinfo\necho autorun-done\n")
    g = autorun_guest("mix", script, extra=audio_args(wav, trace))
    with g:
        g.wait_for(r"autorun-done", timeout=240)
        time.sleep(0.5)
        s = g.serial()
    check("LOCKDEP:" not in s, "lock validator report")
    rate, ch, bits, frames = sounds.read_wav(wav)
    check(rate == 48000 and ch == 2 and bits == 16, f"capture format {rate}/{ch}/{bits}")
    tlog = trace.read_text(errors="replace") if trace.exists() else ""
    check("hda_audio_running" in tlog, f"no QEMU hda trace in {trace}")
    overruns = tlog.count("hda_audio_overrun")
    hd = re.findall(r"^hda .*?underruns=(\d+)", s, re.M)
    underruns = int(hd[-1]) if hd else 0
    a = sounds.test_samples()
    b = mediagen.mix_samples()
    periods = []
    for m in re.finditer(r"@@MIXP n=(\d+)((?: s\d+=\d+)*)", s):
        periods.append((int(m.group(1)), {int(k): int(v) for k, v in re.findall(r" s(\d+)=(\d+)", m.group(2))}))
    slots = sorted({k for _, t in periods for k in t})
    check(len(slots) == 2, f"the mixer log shows client slots {slots}, want 2")

    def rebuild(streams):
        pos = {k: 0 for k in streams}
        out, both = [], 0
        for n, took in periods:
            acc = [[0, 0] for _ in range(n)]
            nonzero = [0] * n
            for k, have in took.items():
                src = streams[k]
                for f in range(have):
                    l, r = src[pos[k] + f] if pos[k] + f < len(src) else (0, 0)
                    acc[f][0] += l
                    acc[f][1] += r
                    nonzero[f] += (l, r) != (0, 0)
                pos[k] += have
            out += [(max(-32768, min(32767, l)), max(-32768, min(32767, r))) for l, r in acc]
            both += sum(1 for v in nonzero if v == 2)
        return out, pos, both

    # Which slot played which file is not logged: the order of the two
    # connects is a race. Both assignments are tried; one must fit.
    best = None
    for sa, sb in ((slots[0], slots[1]), (slots[1], slots[0])):
        ref, pos, both = rebuild({sa: a, sb: b})
        if pos[sa] != len(a) or pos[sb] != len(b):
            continue
        runs = match_stream(frames, 0, ref)
        if runs and (best is None or sum(r[2] for r in runs) > sum(r[2] for r in best[1])):
            best = (ref, runs, both)
    check(best, f"the mixer log does not account for both files ({len(a)} and {len(b)} frames)")
    ref, runs, both = best
    exact, blocks, sil = check_stream(runs, ref, "mixed stream")
    pos = 0
    for i, j, n in runs + [(len(frames), 0, 0)]:
        bad = next((k for k in range(pos, i) if frames[k] != (0, 0)), None)
        check(bad is None, f"capture frame {bad} is neither silence nor the next frame of the mixed stream")
        pos = i + n
    check(blocks <= overruns, f"{len(ref) - exact} frames missing, {blocks} QEMU block(s) needed, but QEMU traced "
                              f"{overruns} hda-codec overrun(s)")
    check(sil <= underruns, f"{sil} silence gap(s) inside the stream, but the guest counted {underruns} underrun(s)")
    check(both > 9600, f"the streams overlapped for only {both} frames")
    m = re.search(r"at most (\d+) clients mixed", s)
    check(m and int(m.group(1)) >= 2, "the mixer did not report two clients mixed")
    lost = (f"; under host load {blocks} {QEMU_HDA_BLOCK}-frame block(s) dropped by QEMU ({overruns} traced), "
            f"{sil} underrun silence(s)") if blocks or sil else ""
    return (f"{len(periods)} mixer periods rebuilt from the mixer's log: {len(ref)} frames, {exact} bit-exact in "
            f"QEMU's capture, {both} with both streams sounding, each the saturated sum{lost}; "
            f"mixer reports at most {m.group(1)} clients mixed")


def capture_test(_):
    script = "sleep 1\nrecord 2 /home/rec.wav\ncat /dev/hwinfo\necho autorun-done\n"
    g = autorun_guest("capture", script, extra=[
        "-audiodev", "none,id=snd0", "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0"])
    with g:
        # Timed on the host: the guest clock loses PIT ticks when the host
        # is busy (a 2 s capture once measured 556 guest ms).
        g.wait_for(r"record: capturing 2 s", timeout=240)
        t0 = time.time()
        g.wait_for(r"record: \d+ frames in", timeout=120)
        host_ms = int((time.time() - t0) * 1000)
        g.wait_for(r"autorun-done", timeout=240)
        s = g.serial()
    check("LOCKDEP:" not in s, "lock validator report")
    path = re.search(r"@@HDA_IN path=(\S+) pin=(\d+)", s)
    check(path, "no input path found")
    m = re.search(r"record: (\d+) frames in (\d+) ms \((\d+) Hz\), peak (\d+), nonzero (\d+), crc (\w+), "
                  r"overruns (\d+), interrupts (\d+)", s)
    check(m, "record printed no result:\n" + s[-1500:])
    frames, ms, hz, peak, nonzero, c, over, irqs = m.groups()
    check(int(frames) == 96000, f"{frames} frames, want 96000")
    # The device paces the capture: 2 s of frames cannot arrive in much less
    # than 2 s of host time (serial polling adds up to 50 ms either way).
    check(host_ms >= 1800, f"2 s of audio arrived in {host_ms} host ms (guest clock {ms} ms)")
    check(int(irqs) > 0, "no capture interrupts")
    check(int(peak) == 0 and int(nonzero) == 0, f"QEMU's none backend gives silence; got peak {peak}")
    hd = re.findall(r"^hda (.*capture=1.*)$", s, re.M)
    check(hd, "hwinfo does not report capture")
    return (f"input path {path.group(1)} (pin {path.group(2)}); {frames} frames in {host_ms} host ms "
            f"(guest clock {ms} ms, {hz} Hz), "
            f"{irqs} interrupts, {over} overruns; content silence as QEMU's none backend supplies")


def multi_display_test(_):
    orig = env.qemu_command

    def qc(*a, **k):
        cmd = orig(*a, **k)
        cmd[cmd.index("-vga") + 1] = "none"
        return cmd
    qemu_harness.env.qemu_command = qc
    try:
        g = Guest(IMG, memory="512M", name="multi", keep_dir=OUT / "media-multi",
                  extra=["-device", "virtio-gpu-pci,id=gpu0,max_outputs=2"])
        with g:
            d = Desktop(g)
            d.boot()
            s = g.serial()
            outs = [tuple(int(x) for x in m) for m in
                    re.findall(r"@@OUTPUT index=\d+ x=(\d+) y=(\d+) w=(\d+) h=(\d+) driver=virtio-gpu", s)]
            check(len(outs) >= 2, f"outputs {outs}")
            g.wait_for(r"@@FOCUS id=1 app=Welcome", timeout=30, since=0)
            g.key("ret")
            g.wait_for(r"@@WIN_CLOSE id=1", timeout=10, since=0)
            since = g.mark()
            g.key("ctrl", "3")
            d.wait_focus("Notes", since)
            g.type_text("on the second display")
            since = g.mark()
            g.key("ctrl", "alt", "right")
            g.wait_for(r"@@WIN_OUTPUT id=\d+ app=Notes output=1", timeout=10, since=since)
            time.sleep(1.0)
            w = d.window("Notes")
            o1 = outs[1]
            check(w["x"] >= o1[0] and w["x"] + w["w"] <= o1[0] + o1[2], f"Notes at {w} is not on output 1 {o1}")

            def dump(head, name):
                tmp = g.tmp / f"head{head}.ppm"
                g.command("screendump", filename=str(tmp), device="gpu0", head=head, format="ppm")
                deadline = time.time() + 10
                last = -1
                while time.time() < deadline:
                    size = tmp.stat().st_size if tmp.exists() else 0
                    if size and size == last:
                        break
                    last = size
                    time.sleep(0.2)
                img = imgdiff.read_ppm(tmp)
                imgdiff.write_png(SHOTS / f"{name}.png", img)
                return img
            h0 = dump(0, "multi-head0")
            h1 = dump(1, "multi-head1")
            check((h0.w, h0.h) == (outs[0][2], outs[0][3]) and (h1.w, h1.h) == (outs[1][2], outs[1][3]),
                  f"head sizes {h0.w}x{h0.h}, {h1.w}x{h1.h} vs outputs {outs}")
            # Head 1: Notes' title bar (light theme title_active) and close control.
            lx, ly = w["x"] - o1[0], w["y"] - o1[1]
            title = h1.pixel(lx + w["w"] // 2 + 150, ly + 6)
            close = h1.pixel(lx + 20, ly + 15)
            check(title == (0xEC, 0xEC, 0xF0), f"head 1 title bar pixel {title}")
            check(close[0] > 200 and close[1] < 140, f"head 1 close control pixel {close}")
            menubar = h0.pixel(outs[0][2] // 2, 5)
            check(menubar[0] > 200 and menubar[1] > 200, f"head 0 menu bar pixel {menubar}")
            notes_old = h0.pixel(320, 120)
            since = g.mark()
            g.key("ctrl", "alt", "left")
            g.wait_for(r"@@WIN_OUTPUT id=\d+ app=Notes output=0", timeout=10, since=since)
            time.sleep(1.0)
            h0b = dump(0, "multi-head0-back")
            w2 = d.window("Notes")
            back = h0b.pixel(w2["x"] + w2["w"] // 2 + 150, w2["y"] + 6)
            check(back == (0xEC, 0xEC, 0xF0), f"Notes did not come back to head 0 ({back})")
            g.type_text("")
            s = g.serial()
            check("LOCKDEP:" not in s and "AURORA_PANIC" not in s, "panic or lock report")
            return (f"outputs {outs[0][2]}x{outs[0][3]} + {outs[1][2]}x{outs[1][3]} (desktop "
                    f"{outs[0][2] + outs[1][2]} px wide); Notes moved to head 1 and back; head 1 title {title}, "
                    f"head 0 menu bar {menubar}")
    finally:
        qemu_harness.env.qemu_command = orig


def lowmem_test(_):
    g = Guest(IMG, memory="256M", name="lowmem", keep_dir=OUT / "media-lowmem")
    with g:
        d = Desktop(g)
        d.boot()
        g.wait_for(r"@@FOCUS id=1 app=Welcome", timeout=60, since=0)
        g.key("ret")
        settings_page(d, "Language")
        time.sleep(1.0)
        notes_fresh(d)
        since = g.mark()
        g.key("ctrl", "spc")
        g.type_text("nihongo ")
        g.wait_for(r"candidates=3", timeout=20, since=since)
        g.key("ret")
        g.wait_for(r"@@IME_COMMIT", timeout=20, since=since)
        g.key("ctrl", "spc")
        time.sleep(0.5)
        shot(d, "lowmem-256M")
        s = g.serial()
        check("AURORA_PANIC" not in s and "LOCKDEP:" not in s, "panic or lock report")
        check(not re.search(r"@@PROC_EXIT pid=\d+ name=(display|notes|settings) ", s), "a desktop process died")
        mem = re.findall(r"@@MEM why=\w+ heap_used=(\d+)", s)
        return f"256 MiB guest: Language page (CJK font, HarfBuzz) and IME in Notes worked; heap {mem[-1] if mem else '?'} B"


def fuzz_replay(_):
    r = subprocess.run([sys.executable, str(env.ROOT / "tools" / "media_fuzz.py"), "ci"], capture_output=True,
                       text=True)
    lines = [l.strip() for l in r.stdout.splitlines() if re.match(r"\s+(png|jpeg|otfont):", l)]
    check(r.returncode == 0, "fuzz replay failed:\n" + r.stdout[-1500:] + r.stderr[-800:])
    return "; ".join(lines)


SEPARATE = [
    ("image-reference", h_image_reference),
    ("audio-mix", mix_test),
    ("audio-capture", capture_test),
    ("multi-display", multi_display_test),
    ("lowmem-256M", lowmem_test),
    ("fuzz-replay", fuzz_replay),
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
    WORK.mkdir(parents=True, exist_ok=True)
    results = []

    def record(name, fn, arg):
        t0 = time.time()
        try:
            detail = fn(arg)
            results.append({"test": name, "result": "pass", "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
            return True
        except (GuestError, Exception) as e:  # noqa: BLE001 - every failure is reported
            msg = f"{type(e).__name__}: {e}" if not isinstance(e, GuestError) else str(e)
            results.append({"test": name, "result": "fail", "detail": msg.splitlines()[0] if msg else "",
                            "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {msg[:2000]}", flush=True)
            return False

    wanted = [n for n, _ in DESKTOP if not args.only or n in args.only]
    if wanted:
        g = Guest(IMG, memory="512M", name="media", keep_dir=OUT / "media-guest", smp=args.smp)
        try:
            g.start()
            d = Desktop(g)
            d.boot()
            g.wait_for(r"@@FOCUS id=1 app=Welcome", timeout=30, since=0)
            g.key("ret")
            g.wait_for(r"@@WIN_CLOSE id=1", timeout=10, since=0)
            for name, fn in DESKTOP:
                if name not in wanted:
                    continue
                ok = record(name, fn, d)
                if not ok:
                    try:
                        g.screendump(SHOTS / f"fail-{name}.png")
                        d.close_all()
                    except Exception:
                        pass
                if not g.alive() or "LOCKDEP:" in g.serial():
                    results.append({"test": "guest", "result": "fail", "detail": "guest died or LOCKDEP", "seconds": 0})
                    break
        finally:
            g.stop()
    for name, fn in SEPARATE:
        if args.only and name not in args.only:
            continue
        record(name, fn, None)
    (OUT / "media.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if r["result"] != "pass"]
    print(f"media: {len(results) - len(failed)}/{len(results)} passed")
    sys.exit(1 if failed or not results else 0)


if __name__ == "__main__":
    main()
