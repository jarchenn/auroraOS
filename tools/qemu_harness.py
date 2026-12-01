"""QEMU test harness: launches a guest with serial capture and a local QMP
socket, injects input, takes screenshots and always cleans up its process.

Every run uses a fresh temporary directory. QMP is bound to 127.0.0.1 on an
ephemeral port. Timeouts are bounded; waits poll observable state (serial
markers) rather than sleeping for fixed periods.
"""
import json
import os
import re
import shutil
import socket
import subprocess
import tempfile
import time
from pathlib import Path

import aurora_env as env


class GuestError(Exception):
    pass


def _free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


# qcode names for characters typed via QMP send-key
_SHIFTED = {
    '!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6', '&': '7', '*': '8', '(': '9', ')': '0',
    '_': 'minus', '+': 'equal', '{': 'bracket_left', '}': 'bracket_right', '|': 'backslash',
    ':': 'semicolon', '"': 'apostrophe', '~': 'grave_accent', '<': 'comma', '>': 'dot', '?': 'slash',
}
_PLAIN = {
    ' ': 'spc', '-': 'minus', '=': 'equal', '[': 'bracket_left', ']': 'bracket_right', '\\': 'backslash',
    ';': 'semicolon', "'": 'apostrophe', '`': 'grave_accent', ',': 'comma', '.': 'dot', '/': 'slash',
    '\n': 'ret', '\t': 'tab',
}


def char_keys(ch: str):
    if 'a' <= ch <= 'z' or '0' <= ch <= '9':
        return [ch]
    if 'A' <= ch <= 'Z':
        return ['shift', ch.lower()]
    if ch in _PLAIN:
        return [_PLAIN[ch]]
    if ch in _SHIFTED:
        return ['shift', _SHIFTED[ch]]
    raise ValueError(f"cannot type {ch!r}")


class Guest:
    def __init__(self, image, memory="256M", firmware="uefi", name="guest", no_reboot=True, keep_dir=None,
                 data_disk=None, network=None, smp=None, extra=None, boot_disk=True):
        self.image = Path(image)
        self.memory = memory
        self.firmware = firmware
        self.no_reboot = no_reboot
        self.tmp = Path(tempfile.mkdtemp(prefix=f"aurora-{name}-"))
        self.keep_dir = Path(keep_dir) if keep_dir else None
        self.serial_path = self.tmp / "serial.log"
        self.proc = None
        self.qmp = None
        self.events = []
        self._buf = b""
        self._pos = 0
        self.cursor = None  # last cursor position reported by the guest (test builds)
        self.data_disk = data_disk  # path to a raw image, kept across start/stop
        self.network = network
        self.extra = list(extra or [])  # 0.8: extra QEMU arguments (devices)
        self.boot_disk = boot_disk      # False: no IDE boot image (boot from a device in `extra`)
        # AURORA_TEST_SMP runs every suite with that many virtual CPUs.
        self.smp = smp if smp is not None else int(os.environ.get("AURORA_TEST_SMP", "1"))

    # ---- lifecycle -------------------------------------------------------
    def start(self):
        img = None
        if self.boot_disk:
            img = self.tmp / "disk.img"
            shutil.copyfile(self.image, img)  # never modify the built image
        vars_copy = None
        if self.firmware == "uefi":
            _, tmpl = env.ovmf()
            env.require("ovmf", tmpl)
            vars_copy = self.tmp / "vars.fd"
            shutil.copyfile(tmpl, vars_copy)
        self.__dict__.pop("_ser_text", None)  # a new QEMU rewrites serial.log
        self._scan_pos = 0
        port = _free_port()
        cmd = env.qemu_command(img, vars_copy, memory=self.memory, firmware=self.firmware,
                               serial=f"file:{self.serial_path}", qmp=f"tcp:127.0.0.1:{port},server=on,wait=off",
                               display="none", no_reboot=self.no_reboot,
                               data_disk=self.data_disk, network=self.network, smp=self.smp,
                               extra=self.extra)
        self.cmdline = cmd
        # QEMU's own messages go to a file. They went to a pipe nobody read
        # while the guest ran: once QEMU had written a pipe buffer's worth
        # of warnings its next write blocked with the big lock held, and the
        # whole VM, QMP included, hung (power suite after the 1.4 + 1.6
        # merge: hda-duplex on the wav audiodev prints "audio: Can not open
        # `adc' (no host audio driver)", about 100 bytes, each time the
        # guest sets the ADC up; the 4 KiB pipe was full during the 41st S3
        # resume).
        self.qemu_log = self.tmp / "qemu.log"
        self._qemu_out = open(self.qemu_log, "wb")
        self.proc = subprocess.Popen(cmd, stdout=self._qemu_out, stderr=subprocess.STDOUT, cwd=self.tmp)
        deadline = time.time() + 20
        while time.time() < deadline:
            if self.proc.poll() is not None:
                out = self.qemu_output()
                raise GuestError(f"QEMU exited early ({self.proc.returncode}): {out}")
            try:
                self.qmp = socket.create_connection(("127.0.0.1", port), timeout=2)
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise GuestError("could not connect to QMP")
        self.qmp.settimeout(10)
        self._qmp_file = self.qmp.makefile("rwb")
        self._qmp_read()  # greeting
        self.command("qmp_capabilities")
        return self

    def stop(self):
        try:
            if self.qmp:
                try:
                    self.command("quit")
                except Exception:
                    pass
                self.qmp.close()
        finally:
            if self.proc and self.proc.poll() is None:
                self.proc.kill()
            if self.proc:
                try:
                    self.proc.wait(timeout=10)
                except Exception:
                    pass
            if getattr(self, "_qemu_out", None):
                self._qemu_out.close()
                self._qemu_out = None
            if self.keep_dir:
                self.keep_dir.mkdir(parents=True, exist_ok=True)
                if self.serial_path.exists():
                    shutil.copyfile(self.serial_path, self.keep_dir / "serial.log")
                log = getattr(self, "qemu_log", None)
                if log and log.exists() and log.stat().st_size:
                    shutil.copyfile(log, self.keep_dir / "qemu.log")
            shutil.rmtree(self.tmp, ignore_errors=True)

    def __enter__(self):
        return self.start()

    def __exit__(self, *a):
        self.stop()

    def qemu_output(self) -> str:
        """What QEMU itself printed (warnings, errors) so far."""
        try:
            return self.qemu_log.read_bytes().decode(errors="replace")
        except (AttributeError, FileNotFoundError):
            return ""

    def alive(self):
        return self.proc and self.proc.poll() is None

    # ---- QMP -----------------------------------------------------------
    def _qmp_read(self):
        while True:
            line = self._qmp_file.readline()
            if not line:
                raise GuestError("QMP connection closed")
            msg = json.loads(line)
            if "event" in msg:
                if msg["event"] == "RESET":
                    self.resets = getattr(self, "resets", 0) + 1
                # 1.4: kept for wait_event (SUSPEND, WAKEUP, ...)
                self.events.append(msg)
                continue
            return msg

    def wait_event(self, name, timeout=60, after=0):
        """Waits until QMP event `name` arrives (the n-th one is
        self.events[after:]); returns the event. Events are read while
        issuing query-status, the cheapest command."""
        deadline = time.time() + timeout
        while True:
            for i in range(after, len(self.events)):
                if self.events[i]["event"] == name:
                    return i, self.events[i]
            if not self.alive():
                raise GuestError(f"QEMU exited while waiting for event {name}")
            if "AURORA_PANIC" in self.serial():
                text = self.serial()
                raise GuestError("guest panicked:\n" + text[text.find("AURORA_PANIC") - 20:][:3000])
            if time.time() > deadline:
                raise GuestError(f"timeout waiting for QMP event {name}\n--- serial tail ---\n{self.serial()[-3000:]}")
            self.command("query-status")
            time.sleep(0.05)

    def hmp(self, line):
        """A human-monitor command (e.g. `o /b 0xe0 0x01`, an I/O port write)."""
        return self.command("human-monitor-command", **{"command-line": line})

    def command(self, name, **args):
        req = {"execute": name}
        if args:
            req["arguments"] = args
        self._qmp_file.write((json.dumps(req) + "\n").encode())
        self._qmp_file.flush()
        resp = self._qmp_read()
        if "error" in resp:
            raise GuestError(f"QMP {name} failed: {resp['error']}")
        return resp.get("return")

    # ---- serial --------------------------------------------------------
    def serial(self) -> str:
        """Everything the guest wrote to COM1 so far. Read incrementally
        (1.0h): the 72-hour soak's log grows to many megabytes and every
        wait polls this 20 times a second. A file that shrank (a new QEMU
        on the same path) is read again from the start."""
        import codecs
        try:
            size = os.path.getsize(self.serial_path)
        except OSError:
            return ""
        if size < getattr(self, "_ser_bytes", 0) or not hasattr(self, "_ser_text"):
            self._ser_bytes, self._ser_text = 0, ""
            self._ser_dec = codecs.getincrementaldecoder("utf-8")(errors="replace")
        if size > self._ser_bytes:
            with open(self.serial_path, "rb") as f:
                f.seek(self._ser_bytes)
                data = f.read(size - self._ser_bytes)
            self._ser_bytes += len(data)
            self._ser_text += self._ser_dec.decode(data)
        return self._ser_text

    def wait_for(self, pattern, timeout=60, since=None, fail_on_panic=True):
        """Wait until regex `pattern` appears in serial output after offset
        `since` (default: the current read position). Returns the match."""
        rx = re.compile(pattern, re.M)
        start = self._pos if since is None else since
        deadline = time.time() + timeout
        while True:
            text = self.serial()
            m = rx.search(text, start)
            if m:
                self._pos = m.end()
                return m
            if fail_on_panic and "AURORA_PANIC" in text[start:]:
                raise GuestError("guest panicked:\n" + text[text.find("AURORA_PANIC", start) - 20:][:3000])
            self._scan_reports(text)
            if fail_on_panic and self._lockdep_at >= 0:
                # the lock validator (test build) found an ordering bug
                raise GuestError("lock validator report:\n" + text[max(0, self._lockdep_at - 20):][:1500])
            if fail_on_panic and self._ubsan_at >= 0:
                # 0.9c: the kernel's undefined-behaviour checker reported something
                raise GuestError("UBSan report:\n" + text[max(0, self._ubsan_at - 20):][:1500])
            if not self.alive():
                raise GuestError(f"QEMU exited while waiting for {pattern!r}\n--- serial tail ---\n{text[-3000:]}")
            if time.time() > deadline:
                raise GuestError(f"timeout waiting for {pattern!r}\n--- serial tail ---\n{text[-3000:]}")
            time.sleep(0.05)

    def _scan_reports(self, text):
        """Finds the first LOCKDEP:/UBSAN: report anywhere in the log,
        scanning only what arrived since the last call (1.0h soak)."""
        pos = getattr(self, "_scan_pos", 0)
        if pos == 0 or pos > len(text):  # first call, or a new log
            pos, self._lockdep_at, self._ubsan_at = 0, -1, -1
        start = max(0, pos - 16)
        if self._lockdep_at < 0:
            self._lockdep_at = text.find("LOCKDEP:", start)
        if self._ubsan_at < 0:
            self._ubsan_at = text.find("UBSAN:", start)
        self._scan_pos = len(text)

    def mark(self):
        """Current end of serial output; use as `since` for later waits."""
        self._pos = len(self.serial())
        return self._pos

    # ---- input ---------------------------------------------------------
    def key(self, *keys, hold_ms=None):
        """Presses keys (a chord: modifiers first) and releases them.

        By default the presses and releases go to QEMU in ONE
        input-send-event command, so the key-up can never lag behind the
        key-down. send-key releases after `hold-time` on a QEMU timer; on a
        loaded host that timer fired late while the guest kept running, the
        display server's key repeat (500 ms) kicked in, and typed commands
        came out as "exxxx..." or overflowed the line (network suite at
        -smp 4, merge 0.8+0.9). hold_ms keeps the old timed behaviour."""
        if hold_ms is not None:
            self.command("send-key", keys=[{"type": "qcode", "data": k} for k in keys], **{"hold-time": hold_ms})
        else:
            ev = [{"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": k}}} for k in keys]
            ev += [{"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": k}}}
                   for k in reversed(keys)]
            self.command("input-send-event", events=ev)
        # Pace by events: a USB boot keyboard reports one key change per
        # poll (10 ms) from a 16-entry queue in QEMU, and the i8042 buffers
        # 16 bytes; a chord is 4+ events.
        time.sleep(0.03 + 0.012 * len(keys) * 2)

    def type_text(self, text):
        # Flow control: the next character is sent only after the display
        # server has logged every key press of this one (@@KEY, test
        # builds). Without it a guest starved by a loaded host fell behind,
        # QEMU's small PS/2 / USB HID queues overflowed and a character was
        # silently lost ("tcpecho 10.0.2.2 3827" for port 53827 in the -smp 8
        # stress of the 0.9.0 merge run). A lost key is now an error here.
        for ch in text:
            keys = char_keys(ch)
            start = os.path.getsize(self.serial_path) if self.serial_path.exists() else 0
            self.key(*keys)
            deadline = time.time() + 15
            while True:
                try:
                    with open(self.serial_path, "rb") as f:
                        f.seek(start)
                        seen = f.read().count(b"@@KEY key=")
                except FileNotFoundError:
                    seen = 0
                if seen >= len(keys):
                    break
                if not self.alive():
                    raise GuestError(f"QEMU exited while typing {text!r}")
                if time.time() > deadline:
                    raise GuestError(f"keystroke {ch!r} of {text!r} never reached the display server "
                                     f"({seen} of {len(keys)} key presses logged)")
                time.sleep(0.01)
        # Let the last key be fully delivered before the caller does
        # something else (e.g. a mouse drag), so no final keystroke is lost.
        time.sleep(0.15)

    def mouse_move(self, dx, dy):
        """Relative PS/2 motion, split into small steps (the PS/2 protocol
        carries at most +-255 per packet)."""
        while dx or dy:
            sx = max(-60, min(60, dx))
            sy = max(-60, min(60, dy))
            self.command("input-send-event", events=[
                {"type": "rel", "data": {"axis": "x", "value": sx}},
                {"type": "rel", "data": {"axis": "y", "value": sy}}])
            dx -= sx
            dy -= sy
            time.sleep(0.01)

    def mouse_button(self, down, button="left"):
        self.command("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": button}}])
        time.sleep(0.03)

    def mouse_wheel(self, steps):
        """Wheel clicks: positive = up (away from the user)."""
        button = "wheel-up" if steps > 0 else "wheel-down"
        for _ in range(abs(steps)):
            self.command("input-send-event", events=[{"type": "btn", "data": {"down": True, "button": button}}])
            self.command("input-send-event", events=[{"type": "btn", "data": {"down": False, "button": button}}])
            time.sleep(0.05)

    def screendump_ppm(self, path):
        """Raw screendump (PPM) for pixel comparisons (tools/imgdiff.py)."""
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.tmp / "shot.ppm"
        if tmp.exists():
            tmp.unlink()
        self.command("screendump", filename=str(tmp), format="ppm")
        deadline = time.time() + 10
        last = -1
        while time.time() < deadline:
            size = tmp.stat().st_size if tmp.exists() else 0
            if size and size == last:
                break
            last = size
            time.sleep(0.1)
        shutil.copyfile(tmp, path)
        return path

    def screendump(self, path):
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.tmp / "shot.png"
        self.command("screendump", filename=str(tmp), format="png")
        deadline = time.time() + 10
        while time.time() < deadline and (not tmp.exists() or tmp.stat().st_size == 0):
            time.sleep(0.05)
        time.sleep(0.2)
        shutil.copyfile(tmp, path)
        return path
