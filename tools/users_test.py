#!/usr/bin/env python3
"""1.3 acceptance: multi-user and sandboxing, in QEMU (test build).

  login-screen      boot with `login` on the kernel command line (the test
                    build's root autologin is off then, as in a release
                    build): the first-account screen, typing with the PS/2
                    keyboard, the session's apps run as that user (uid,
                    home), an interactive `sudo` with a wrong then the right
                    password, Log Out from the Aurora menu, a wrong password
                    and a rate-limited retry at the login screen, the right
                    one; after a power cycle the account is still there; the
                    audit log on the data disk (read on the host with an
                    independent PFS reader) holds every event
  home-isolation    user B cannot read, list, write into or remove from user
                    A's home (and the other way round); each user can use
                    their own; root can
  sandbox           a sandboxed program (as a user and as root) cannot open,
                    stat, list, create, rename, remove or execute anything
                    outside its grant, cannot open ungranted devices, cannot
                    create sockets or resolve names without --net, cannot
                    elevate, signal outside its sandbox or widen its grants;
                    children inherit all of it; with --net sockets work;
                    every denial is in the audit log
  elevation         sudo/su: wrong password, rate limiting, a non-admin, a
                    locked root, the right passwords; every failed
                    elevation the tools reported has exactly one audit line,
                    stored on the data disk; the log is unreadable for users
                    and cannot be truncated, rewritten, renamed or removed,
                    even by root; it survives a reboot

Set AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/users-smpN.json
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
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from upgrade_test import pfs_snapshot  # noqa: E402  (independent PFS reader)

OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
WORK = env.RESULTS / "users-work"
MIB = 1024 * 1024
SMP = os.environ.get("AURORA_TEST_SMP", "1")
results = []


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
    with open(path, "wb") as f:
        f.truncate(size)
    return path


def no_lockdep(g):
    s = g.serial()
    check("LOCKDEP:" not in s, "lock validator report in the serial log")
    check("AURORA_PANIC" not in s, "kernel panic")


def wait_exit(g, timeout):
    deadline = time.time() + timeout
    while g.alive() and time.time() < deadline:
        time.sleep(0.2)
    check(not g.alive(), "the guest did not power off")


def audits(text):
    """Audit events from @@AUDIT markers: list of (stored, line)."""
    return [(m.group(1) == "1", m.group(2)) for m in re.finditer(r"^@@AUDIT stored=(\d) (.*?)\r?$", text, re.M)]


def disk_audit_log(disk):
    """The audit log as stored on the data disk (host-side PFS reader)."""
    files, _, _ = pfs_snapshot(disk, first_lba=0)
    log = b""
    for name in (".aurora/audit.log.1", ".aurora/audit.log", "/.aurora/audit.log.1", "/.aurora/audit.log"):
        if name in files:
            log += files[name][5]
    meta = files.get(".aurora/audit.log") or files.get("/.aurora/audit.log")
    return log.decode(errors="replace"), meta, files


def autorun(name, script, disk, cmdline="", network=None):
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=cmdline, autorun_script=script)
    return Guest(img, data_disk=str(disk), keep_dir=OUT / f"users-{name}", name=name, memory="512M", network=network)


def section(serial, begin, end):
    i = serial.find(begin)
    j = serial.find(end, i + 1)
    check(i >= 0 and j > i, f"markers {begin}/{end} missing")
    return serial[i:j]


# ---- desktop helper ---------------------------------------------------------------

class Desk:
    """Mouse and keyboard on the desktop with geometry from the markers."""

    def __init__(self, g):
        self.g = g
        m = re.findall(r"@@CURSOR x=(\d+) y=(\d+)", g.serial())
        self.cursor = (int(m[-1][0]), int(m[-1][1]))
        s = re.findall(r"@@SCREEN w=(\d+) h=(\d+)", g.serial())
        self.screen = (int(s[-1][0]), int(s[-1][1]))

    def move_to(self, x, y):
        dx, dy = x - self.cursor[0], y - self.cursor[1]
        if dx or dy:
            since = self.g.mark()
            self.g.mouse_move(dx, dy)
            self.g.wait_for(rf"@@CURSOR x={x} y={y}\b", timeout=15, since=since)
            self.cursor = (x, y)

    def click(self, x, y):
        self.move_to(x, y)
        since = self.g.mark()
        self.g.mouse_button(True)
        self.g.wait_for(rf"@@CLICK x={x} y={y}", timeout=10, since=since)
        self.g.mouse_button(False)
        time.sleep(0.2)

    def menu_item(self, index_of_label, labels_before):
        """Clicks an item of the Aurora menu: labels_before items of 24 px and
        separators of 9 px come before it."""
        m = re.findall(r"@@MENUBAR aurora_x=(\d+)", self.g.serial())
        since = self.g.mark()
        self.click(int(m[-1]), 12)
        mm = self.g.wait_for(r"@@MENU open=aurora x=(\d+) y=(\d+) w=(\d+) h=(\d+)", timeout=10, since=since)
        x, y = int(mm.group(1)), int(mm.group(2))
        items, seps = labels_before
        self.click(x + 40, y + 6 + items * 24 + seps * 9 + 12)

    def terminal(self, line, expect=None, timeout=60):
        since = self.g.mark()
        self.g.type_text(line + "\n")
        self.g.wait_for(r"@@TERM aurora:\S*\$ " + re.escape(line) + r"\s*$", timeout=timeout, since=since)
        if expect:
            return self.g.wait_for(expect, timeout=timeout, since=since)
        return None


def login_typing(g, text):
    time.sleep(0.4)
    g.type_text(text + "\n")


# ---- scenarios ----------------------------------------------------------------------

PW_ALICE = "alice-pass-17"
PW_BOB = "bob-pass-29"
PW_ROOT = "root-pass-41"


@scenario
def login_screen():
    disk = blank(WORK / f"login-home-{SMP}.img", 32 * MIB)
    img = hwimage.build(WORK / "boot-login.img", cmdline="login")
    g = Guest(img, data_disk=str(disk), keep_dir=OUT / "users-login", name="login", memory="512M")
    notes = []
    with g:
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=240, since=0)
        g.wait_for(r"@@LOGIN_SCREEN mode=create users=1 first=-", timeout=120, since=0)
        time.sleep(1.0)
        g.screendump(OUT / "users-login-create.png")
        serial = g.serial()
        check("@@SESSION " not in serial, "a session started without a login")
        check(not re.search(r"@@LAUNCH program=welcome", serial), "Welcome started before the login")
        lp = re.search(r"@@LAUNCH program=login arg= result=0 pid=(\d+)", serial)
        check(lp, "the login screen was not started")
        check(re.search(rf"@@PROC_EXEC pid={lp.group(1)} name=login", serial), "login did not exec through runas")
        # Shortcuts do nothing before a login.
        since = g.mark()
        g.key("ctrl", "1")
        g.wait_for(r"@@LAUNCH program=terminal arg= result=refused pid=-1 reason=no-session", timeout=20, since=since)
        notes.append("before login: no session, Ctrl+1 refused")
        # First account: name, password, repeat.
        since = g.mark()
        login_typing(g, "alice")
        login_typing(g, PW_ALICE)
        login_typing(g, PW_ALICE)
        g.wait_for(r"@@LOGIN user=alice ok=1 err=0", timeout=120, since=since)
        g.wait_for(r"@@SESSION user=alice uid=1000 home=/home/alice method=first-account", timeout=30, since=since)
        w = g.wait_for(r"@@LAUNCH program=welcome arg= result=0 pid=(\d+)", timeout=30, since=since)
        g.wait_for(rf"@@PROC_EXEC pid={w.group(1)} name=welcome", timeout=30, since=since)
        g.wait_for(r"@@FOCUS id=\d+ app=Welcome", timeout=60, since=since)
        notes.append("first account alice (uid 1000) created on the login screen; Welcome runs via runas")
        since = g.mark()
        g.key("ret")  # dismiss Welcome
        g.wait_for(r"@@CLIENT_GONE app=Welcome ", timeout=30, since=since)
        since = g.mark()
        g.key("ctrl", "1")
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=since)
        time.sleep(0.5)
        d = Desk(g)
        d.terminal("id", r"@@TERM uid=1000\(alice\) gid=1000\(alice\)")
        d.terminal("pwd", r"@@TERM /home/alice\s*$")
        d.terminal("cat /home/.aurora/accounts", r"@@TERM cat: /home/.aurora/accounts: permission denied")
        notes.append("Terminal runs as alice in /home/alice; the account file is unreadable")
        # Interactive sudo through the Terminal's pty: wrong, then right.
        since = g.mark()
        g.type_text("sudo id\n")
        g.wait_for(r"@@PASSWORD_PROMPT pid=\d+ tty=1", timeout=60, since=since)
        g.type_text("not-the-password\n")
        g.wait_for(r"@@AUDIT stored=1 .*elevate fail method=sudo reason=bad-password user=alice", timeout=60,
                   since=since)
        g.wait_for(r"@@TERM sudo: wrong password", timeout=30, since=since)
        time.sleep(3.0)  # the 1 s back-off after a failure
        since = g.mark()
        g.type_text("sudo id\n")
        g.wait_for(r"@@PASSWORD_PROMPT pid=\d+ tty=1", timeout=60, since=since)
        g.type_text(PW_ALICE + "\n")
        g.wait_for(r"@@AUDIT stored=1 .*elevate ok method=sudo user=alice", timeout=60, since=since)
        g.wait_for(r"@@TERM uid=0\(root\)", timeout=30, since=since)
        notes.append("interactive sudo: wrong password refused and logged, right one gives uid 0")
        # Log Out from the Aurora menu (About, Settings, Welcome, Dark | sep | 1.4 Sleep, Log Out).
        since = g.mark()
        d.menu_item("Log Out", (5, 1))
        g.wait_for(r"@@SESSION_END user=alice uid=1000", timeout=30, since=since)
        g.wait_for(r"@@LOGIN_SCREEN mode=login users=2 first=alice", timeout=60, since=since)
        time.sleep(1.0)
        g.screendump(OUT / "users-login.png")
        g.wait_for(r"@@AUDIT stored=1 .*user uid=0 .*msg=logout user=alice", timeout=30, since=since)
        notes.append("Log Out ended the session and showed the login screen")
        # A wrong password, an immediate retry (rate limited or wrong), the right one.
        since = g.mark()
        login_typing(g, "wrong-one")
        g.wait_for(r"@@LOGIN user=alice ok=0 err=13", timeout=120, since=since)
        g.wait_for(r"@@AUDIT stored=1 .*login fail method=login reason=bad-password user=alice", timeout=30,
                   since=since)
        since2 = g.mark()
        g.type_text("wrong-two\n")
        m = g.wait_for(r"@@LOGIN user=alice ok=0 err=(11|13)", timeout=120, since=since2)
        limited = m.group(1) == "11"
        g.wait_for(r"@@AUDIT stored=1 .*login fail method=login reason=(rate-limited|bad-password) user=alice",
                   timeout=30, since=since2)
        time.sleep(5.0)
        since = g.mark()
        login_typing(g, PW_ALICE)
        g.wait_for(r"@@LOGIN user=alice ok=1 err=0", timeout=120, since=since)
        g.wait_for(r"@@SESSION user=alice uid=1000 home=/home/alice method=password", timeout=30, since=since)
        notes.append("login screen: wrong password refused (EACCES), retry " +
                     ("rate limited (EAGAIN)" if limited else "refused (the 1 s back-off had passed)") +
                     ", right password logs in")
        no_lockdep(g)
        first_serial = g.serial()
    # Power cycle: the account and the log are on the data disk.
    g = Guest(img, data_disk=str(disk), keep_dir=OUT / "users-login2", name="login2", memory="512M")
    with g:
        g.wait_for(r"@@LOGIN_SCREEN mode=login users=2 first=alice", timeout=240, since=0)
        since = g.mark()
        login_typing(g, PW_ALICE)
        g.wait_for(r"@@SESSION user=alice uid=1000 home=/home/alice method=password", timeout=120, since=since)
        no_lockdep(g)
        second_serial = g.serial()
    notes.append("after a power cycle the login screen offers alice and her password works")
    log, meta, _ = disk_audit_log(disk)
    want = ["account add user=alice uid=1000 admin=1", "login ok user=alice", "elevate fail method=sudo reason=bad-password",
            "elevate ok method=sudo user=alice", "msg=logout user=alice", "login fail method=login reason=bad-password"]
    for w_ in want:
        check(w_ in log, f"audit log on the disk lacks {w_!r}:\n{log[-3000:]}")
    stored = [line for ok, line in audits(first_serial) + audits(second_serial) if ok]
    for line in stored:
        check(line in log, f"an event reported as stored is not on the disk: {line}")
    check(meta and meta[1] == 0o600 and meta[2] == 0 and meta[3] == 0, f"audit log mode/owner on disk: {meta}")
    notes.append(f"audit log on the disk (host PFS reader, root 0600): all {len(stored)} stored events present")
    return "; ".join(notes)


HOME_SCRIPT = f"""echo USR-BEGIN
echo {PW_ALICE} | useradd -S --admin alice
echo {PW_BOB} | useradd -S bob
users
ls -l /home
su alice -c "echo top-secret > /home/alice/secret.txt"
su alice -c "chmod 666 /home/alice/secret.txt"
su alice -c "mkdir /home/alice/docs"
echo T1-OWNER-READ
su alice -c "cat /home/alice/secret.txt"
echo T2-BOB-READ
su bob -c "cat /home/alice/secret.txt"
echo T3-BOB-LIST
su bob -c "ls /home/alice"
echo T4-BOB-WRITE
su bob -c "echo intruder > /home/alice/x.txt"
echo T5-BOB-APPEND
su bob -c "echo intruder >> /home/alice/secret.txt"
echo T6-BOB-RM
su bob -c "rm /home/alice/secret.txt"
echo T7-BOB-CD
su bob -c "cd /home/alice/docs"
echo T8-BOB-OWN
su bob -c "echo mine > /home/bob/own.txt"
su bob -c "cat /home/bob/own.txt"
echo T9-ALICE-READ-BOB
su alice -c "cat /home/bob/own.txt"
echo T10-ROOT-READ
cat /home/alice/secret.txt
echo T11-END
id
echo USR-END
poweroff
"""


@scenario
def home_isolation():
    disk = blank(WORK / f"home-home-{SMP}.img", 32 * MIB)
    g = autorun("home", HOME_SCRIPT, disk)
    with g:
        g.wait_for(r"USR-END", timeout=600, since=0)
        wait_exit(g, 120)
        no_lockdep(g)
        serial = g.serial()
    body = section(serial, "USR-BEGIN", "USR-END")
    check(re.search(r"alice\s+uid=1000\s+home=/home/alice\s+admin", body), f"users list: {body[:2000]}")
    check(re.search(r"bob\s+uid=1001\s+home=/home/bob", body), "bob missing from users")

    def part(a, b):
        return section(body, a, b)
    check("top-secret" in part("T1-OWNER-READ", "T2-BOB-READ"), "alice cannot read her own file")
    denied = {
        "T2-BOB-READ": ("T3-BOB-LIST", r"cat: /home/alice/secret.txt: Permission denied"),
        "T3-BOB-LIST": ("T4-BOB-WRITE", r"ls: /home/alice: Permission denied"),
        "T4-BOB-WRITE": ("T5-BOB-APPEND", r"/home/alice/x.txt: Permission denied"),
        "T5-BOB-APPEND": ("T6-BOB-RM", r"/home/alice/secret.txt: Permission denied"),
        "T6-BOB-RM": ("T7-BOB-CD", r"Permission denied"),
        "T7-BOB-CD": ("T8-BOB-OWN", r"cd: /home/alice/docs: Permission denied"),
        "T9-ALICE-READ-BOB": ("T10-ROOT-READ", r"cat: /home/bob/own.txt: Permission denied"),
    }
    for a, (b, rx) in denied.items():
        txt = part(a, b)
        check(re.search(rx, txt), f"{a}: expected a refusal ({rx}), got: {txt[:600]}")
        check("top-secret" not in txt and "mine" not in txt.split("\n", 1)[-1], f"{a}: data leaked: {txt[:600]}")
    check("mine" in part("T8-BOB-OWN", "T9-ALICE-READ-BOB"), "bob cannot use his own home")
    check("top-secret" in part("T10-ROOT-READ", "T11-END"), "root cannot read alice's file (or it was changed)")
    check("intruder" not in part("T10-ROOT-READ", "T11-END"), "bob's append reached alice's file")
    files, _, _ = pfs_snapshot(disk, first_lba=0)
    sec = files.get("alice/secret.txt") or files.get("/alice/secret.txt")
    home_a = files.get("alice") or files.get("/alice")
    check(sec and sec[5] == b"top-secret\n" and sec[2] == 1000, f"alice's file on the disk: {sec}")
    check(home_a and home_a[1] == 0o700 and home_a[2] == 1000, f"/home/alice on the disk: {home_a and home_a[:5]}")
    check(not any(p.endswith("x.txt") for p in files), "bob created a file in alice's home")
    return ("bob cannot read (even a 0666 file), list, create in, append to, remove from or cd into "
            "/home/alice (0700, uid 1000 on the disk); alice cannot read bob's; each reads their own; root reads both")


SANDBOX_SCRIPT = f"""echo SB-BEGIN
echo {PW_ALICE} | useradd -S --admin alice
su alice -c "mkdir /home/alice/box"
su alice -c "echo private > /home/alice/secret.txt"
su alice -c "cp /system/bin/true /home/alice/prog"
echo SB1-USER
su alice -c "sandbox --rw /home/alice/box sbtest deny /home/alice/box /home/alice/secret.txt /home/alice/prog"
echo SB2-ROOT
mkdir /tmp/rbox
cp /system/bin/true /tmp/rprog
sandbox --rw /tmp/rbox sbtest deny /tmp/rbox /home/notes/example.txt /tmp/rprog
echo SB3-NONET
sandbox sbtest net
echo SB4-NET
sandbox --net sbtest net
echo SB5-NESTED
su alice -c "sandbox --ro /home/alice/box sandbox --rw /home/alice/box sbtest net"
echo SB6-SHELL
sandbox --rw /tmp/rbox sh -c "cat /home/notes/example.txt; ls /home; echo inside > /tmp/rbox/f.txt; cat /tmp/rbox/f.txt"
echo SB7-CALLS
sandbox sbtest calls
echo SB8-AUDIT
audit stats
echo SB-END
poweroff
"""


@scenario
def sandbox():
    disk = blank(WORK / f"sandbox-home-{SMP}.img", 32 * MIB)
    g = autorun("sandbox", SANDBOX_SCRIPT, disk, network=True)
    with g:
        g.wait_for(r"SB-END", timeout=600, since=0)
        wait_exit(g, 120)
        no_lockdep(g)
        serial = g.serial()
    body = section(serial, "SB-BEGIN", "SB-END")
    notes = []
    for a, b, who in (("SB1-USER", "SB2-ROOT", "alice"), ("SB2-ROOT", "SB3-NONET", "root")):
        txt = section(body, a, b)
        m = re.search(r"sbtest: (\d+)/(\d+) passed", txt)
        fails = re.findall(r"sbtest: (\S+) FAIL", txt)
        check(m and m.group(1) == m.group(2) and int(m.group(2)) >= 25, f"sbtest as {who}: {m and m.group(0)} {fails}")
        notes.append(f"as {who}: sbtest {m.group(1)}/{m.group(2)}")
    txt = section(body, "SB3-NONET", "SB4-NET")
    check(re.search(r"sbtest: 0/2 passed", txt), f"sockets without --net: {txt[:800]}")
    txt = section(body, "SB4-NET", "SB5-NESTED")
    check(re.search(r"sbtest: 2/2 passed", txt), f"sockets with --net: {txt[:800]}")
    notes.append("TCP/UDP sockets refused without --net, allowed with it")
    txt = section(body, "SB5-NESTED", "SB6-SHELL")
    check("sandbox: cannot widen the current sandbox" in txt and "sbtest:" not in txt, f"nested widen: {txt[:800]}")
    notes.append("a sandbox inside a read-only sandbox cannot grant itself write access")
    txt = section(body, "SB6-SHELL", "SB7-CALLS")
    check(re.search(r"cat: /home/notes/example.txt: Permission denied", txt) and
          re.search(r"ls: /home: Permission denied", txt) and "inside" in txt, f"sandboxed sh: {txt[:1200]}")
    notes.append("a sandboxed sh (and its children cat, ls) reaches only its grant")
    # Integration of 1.3 with 0.9/1.4/1.5/1.8: their system calls are
    # covered by the sandbox too (net grant for sockets, privilege for the
    # rest; power status and hardening status stay readable).
    txt = section(body, "SB7-CALLS", "SB8-AUDIT")
    m = re.search(r"sbtest: (\d+)/(\d+) passed", txt)
    check(m and m.group(1) == m.group(2) and int(m.group(2)) == 12,
          f"newer system calls in a sandbox: {m and m.group(0)} {re.findall(r'sbtest: (\S+) FAIL', txt)}")
    notes.append(f"0.9/1.4/1.5/1.8 system calls in a sandbox: {m.group(1)}/{m.group(2)}")
    # Every denial sbtest provoked is in the audit log, stored on the disk.
    ev = audits(serial)
    check(all(ok for ok, _ in ev), "an audit event was not stored")
    deny = [line for _, line in ev if "sandbox deny" in line]
    starts = [line for _, line in ev if "sandbox start" in line]
    expected_deny_ops = ["op=open path=/home/alice/secret.txt", "op=stat path=/home/alice/secret.txt",
                         "op=create path=/home/alice/escaped.txt", "op=rename", "op=unlink", "op=mkdir", "op=chdir",
                         "op=open device=/dev/console", "op=socket need=net", "op=resolve need=net",
                         "op=connect need=display", "op=exec path=/home/alice/prog", "op=sandbox-widen",
                         "op=open path=/tmp/rbox/inside.txt want=w"]
    for e in expected_deny_ops:
        check(any(e in line for line in deny), f"no audit line for a denial with {e!r}")
    check(any("elevate fail reason=sandbox" in line for _, line in ev), "sandboxed sudo not audited")
    log, _, _ = disk_audit_log(disk)
    for line in deny + starts:
        check(line in log, f"denial not on the disk: {line}")
    notes.append(f"{len(deny)} denials and {len(starts)} sandbox starts in the audit log on the disk")
    return "; ".join(notes)


ELEV_SCRIPT = f"""echo EL-BEGIN
echo {PW_ALICE} | useradd -S --admin alice
echo {PW_BOB} | useradd -S bob
echo E1-WRONG
su alice -c "echo wrong-one | sudo -S id"
echo E2-RETRY
su alice -c "echo wrong-two | sudo -S id"
sleep 5
echo E3-RIGHT
su alice -c "echo {PW_ALICE} | sudo -S id"
echo E4-NOTADMIN
su bob -c "echo {PW_BOB} | sudo -S id"
echo E5-SU-ROOT-LOCKED
su alice -c "echo anything | su -S root -c id"
sleep 3
echo E6-SU-USER-WRONG
su bob -c "echo wrong | su -S alice -c id"
echo {PW_ROOT} | passwd -S root
sleep 5
echo E7-SU-ROOT
su alice -c "echo {PW_ROOT} | su -S root -c id"
echo E8-LOG-USER
su alice -c "cat /home/.aurora/audit.log"
su alice -c "echo forged >> /home/.aurora/audit.log"
su alice -c "audit log hello-from-alice"
echo E9-LOG-ROOT
echo forged >> /home/.aurora/audit.log
echo forged > /home/.aurora/audit.log
rm /home/.aurora/audit.log
mv /home/.aurora/audit.log /home/moved.log
rm /home/.aurora/accounts
rmdir /home/.aurora
echo E10-STATS
audit stats
echo EL-END
poweroff
"""


@scenario
def elevation():
    disk = blank(WORK / f"elev-home-{SMP}.img", 32 * MIB)
    g = autorun("elev", ELEV_SCRIPT, disk)
    with g:
        g.wait_for(r"EL-END", timeout=900, since=0)
        wait_exit(g, 120)
        no_lockdep(g)
        serial = g.serial()
    body = section(serial, "EL-BEGIN", "EL-END")
    notes = []

    def part(a, b):
        return section(body, a, b)
    check("sudo: wrong password" in part("E1-WRONG", "E2-RETRY"), "wrong sudo password not refused")
    t = part("E2-RETRY", "E3-RIGHT")
    check("too many failed attempts" in t or "sudo: wrong password" in t, f"retry: {t[:500]}")
    limited = "too many failed attempts" in t
    check(re.search(r"uid=0\(root\)", part("E3-RIGHT", "E4-NOTADMIN")), "the right password did not elevate")
    t = part("E4-NOTADMIN", "E5-SU-ROOT-LOCKED")
    check("is not an administrator" in t and "uid=0" not in t, f"bob elevated: {t[:500]}")
    t = part("E5-SU-ROOT-LOCKED", "E6-SU-USER-WRONG")
    check("su: authentication failure" in t and "uid=0" not in t, f"locked root: {t[:500]}")
    t = part("E6-SU-USER-WRONG", "E7-SU-ROOT")
    check("su: authentication failure" in t and "uid=1000" not in t, f"su to alice: {t[:500]}")
    check(re.search(r"uid=0\(root\)", part("E7-SU-ROOT", "E8-LOG-USER")), "su with root's password failed")
    notes.append("sudo: wrong password refused, retry " + ("rate limited" if limited else "refused") +
                 ", right password elevates; non-admin refused; su to a locked root refused, works once root has a password")
    t = part("E8-LOG-USER", "E9-LOG-ROOT")
    check(t.count("Permission denied") >= 2, f"alice reached the log: {t[:600]}")
    t = part("E9-LOG-ROOT", "E10-STATS")
    # EPERM (newlib calls it "Not owner") for every one of the six changes.
    check(t.count(": Not owner") == 6, f"root changed the log or the account file: {t[:1500]}")
    notes.append("users cannot read or append to the log; root cannot truncate, rewrite, remove or rename it or the account file")
    # Every failed elevation the tools reported has exactly one stored audit line.
    tool_fails = re.findall(r"^@@(SUDO result=fail errno=\d+|SU result=fail errno=\d+ user=root)", serial, re.M)
    ev = audits(serial)
    check(all(ok for ok, _ in ev), f"unstored audit events: {[l for ok, l in ev if not ok]}")
    elev_fail = [line for _, line in ev if " elevate fail " in f" {line}"]
    check(len(tool_fails) == 4 and len(elev_fail) == len(tool_fails),
          f"{len(tool_fails)} failed elevations reported, {len(elev_fail)} audited: {elev_fail}")
    reasons = sorted(re.search(r"reason=(\S+)", l).group(1) for l in elev_fail)
    check(reasons.count("not-admin") == 1 and reasons.count("locked") == 1, f"reasons: {reasons}")
    check(any("su fail method=su reason=bad-password user=alice" in l for _, l in ev), "su to alice not audited")
    check(any("msg=hello-from-alice" in l and "uid=1000" in l for _, l in ev), "user event missing")
    log, meta, files = disk_audit_log(disk)
    for line in elev_fail:
        check(line in log, f"failed elevation not on the disk: {line}")
    check("forged" not in log, "a forged line reached the log")
    check(meta and meta[1] == 0o600 and meta[2] == 0, f"log mode/owner: {meta}")
    acc = files.get(".aurora/accounts") or files.get("/.aurora/accounts")
    check(acc and acc[1] == 0o600 and b"$argon2id$v=19$m=32768,t=3,p=1$" in acc[5] and PW_ALICE.encode() not in acc[5],
          "account file: mode or hash format wrong, or a password in clear")
    notes.append(f"{len(elev_fail)} failed elevations = {len(elev_fail)} audit lines ({', '.join(reasons)}), all on the disk")
    # A reboot: the log is still there and grows.
    g = autorun("elev2", "echo R-BEGIN\naudit show 400\necho R-END\npoweroff\n", disk)
    with g:
        g.wait_for(r"R-END", timeout=600, since=0)
        wait_exit(g, 120)
        no_lockdep(g)
        s2 = g.serial()
    shown = section(s2, "R-BEGIN", "R-END")
    for line in elev_fail:
        check(line in shown, f"after the reboot `audit show` lacks: {line}")
    notes.append("after a reboot `audit show` lists them")
    return "; ".join(notes)


ALL = [login_screen, home_isolation, sandbox, elevation]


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
    print(f"users: {ok}/{len(results)} passed (QEMU {SMP} CPU(s))", flush=True)
    (OUT / f"users-smp{SMP}.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
